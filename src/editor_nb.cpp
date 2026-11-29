#include "editor_nb.h"

#include <commctrl.h>
#include <richedit.h>
#include <ole2.h>
#include <richole.h>
#include <tom.h>
#include <string>
#include <wctype.h>
#include <map>

// ===========================================================================
// Per-document Notbad state. struct Document (base) does not hold these fields;
// this module owns NbDocState and indexes it by Document*.
// ===========================================================================
static std::map<Document*, NbDocState> g_nbDocStates;

NbDocState* NbDoc(Document* pDoc)
{
    if (pDoc == NULL)
        return NULL;

    std::map<Document*, NbDocState>::iterator it = g_nbDocStates.find(pDoc);
    if (it == g_nbDocStates.end())
        it = g_nbDocStates.emplace(pDoc, NbDocState{}).first;

    return &it->second;
}

void NbDocStateDestroy(Document* pDoc)
{
    std::map<Document*, NbDocState>::iterator it = g_nbDocStates.find(pDoc);
    if (it == g_nbDocStates.end())
        return;

    if (it->second.pHighlightRange != NULL)
    {
        it->second.pHighlightRange->Release();
        it->second.pHighlightRange = NULL;
    }
    if (it->second.pSelectionRange != NULL)
    {
        it->second.pSelectionRange->Release();
        it->second.pSelectionRange = NULL;
    }

    g_nbDocStates.erase(it);
}

// ===========================================================================
// RichEdit + subclass.
// ===========================================================================

static LPCWSTR g_pszRichEditClass = NULL;
static HMODULE g_hRichEditLib = NULL;

static LPCWSTR GetRichEditClass(void)
{
    if (g_pszRichEditClass != NULL)
        return g_pszRichEditClass;

    g_hRichEditLib = LoadLibraryW(L"Msftedit.dll");
    if (g_hRichEditLib != NULL)
    {
        g_pszRichEditClass = L"RICHEDIT50W";
        return g_pszRichEditClass;
    }

    g_hRichEditLib = LoadLibraryW(L"Riched20.dll");
    g_pszRichEditClass = L"RichEdit20W";
    return g_pszRichEditClass;
}

// Updates the tab/window titles and menus after the "modified" state was
// changed outside the normal edit flow.
static void RefreshModifiedUi(HWND hEdit)
{
    Document* pDoc = DocFromEdit(hEdit);

    if (pDoc == NULL)
        return;

    DocUpdateTabTitle(pDoc);
    if (pDoc == g_pActiveDoc)
        UpdateWindowTitle();
    UpdateEditMenuState(g_hWndMain);
}

// ===========================================================================
// RichEdit context menu (right mouse button).
//
// RichEdit has no built-in context menu. The popup reuses the Edit menu
// commands (IDM_*), so the labels/shortcuts already localized by the language
// system are reused. Cut/Copy/Paste go through the existing handlers, which
// work with plain Unicode text (without inheriting formatting from other
// editors).
// ===========================================================================

static LPCWSTR NbContextMenuKey(UINT id)
{
    switch (id)
    {
    case IDM_UNDO:   return L"IDM_UNDO";
    case IDM_CUT:    return L"IDM_CUT";
    case IDM_COPY:   return L"IDM_COPY";
    case IDM_PASTE:  return L"IDM_PASTE";
    case IDM_DELETE: return L"IDM_DELETE";
    }

    return NULL;
}

// Main-menu submenu that contains the command (e.g.: the Edit submenu).
static HMENU NbFindSubmenuByCommand(HMENU hMenu, UINT id)
{
    int count;
    int i;

    if (hMenu == NULL)
        return NULL;

    count = GetMenuItemCount(hMenu);
    for (i = 0; i < count; ++i)
    {
        MENUITEMINFOW mii = {};

        mii.cbSize = sizeof(mii);
        mii.fMask  = MIIM_SUBMENU;
        if (!GetMenuItemInfoW(hMenu, (UINT)i, TRUE, &mii) || mii.hSubMenu == NULL)
            continue;
        if (GetMenuState(mii.hSubMenu, id, MF_BYCOMMAND) != (UINT)-1)
            return mii.hSubMenu;
    }

    return NULL;
}

static void NbAppendContextItem(HMENU hPopup, HMENU hSource, UINT id, UINT flags)
{
    WCHAR szText[256] = {};
    LPCWSTR lpText = NULL;

    // Already-localized text (label + shortcut) from the Edit submenu.
    if (hSource != NULL &&
        GetMenuStringW(hSource, id, szText, ARRAYSIZE(szText), MF_BYCOMMAND) > 0)
    {
        lpText = szText;
    }

    if (lpText == NULL)
    {
        LPCWSTR lpKey = NbContextMenuKey(id);

        if (lpKey != NULL)
            lpText = LangGetString(lpKey);
    }

    if (lpText == NULL)
    {
        switch (id)
        {
        case IDM_UNDO:   lpText = L"&Undo";   break;
        case IDM_CUT:    lpText = L"Cu&t";    break;
        case IDM_COPY:   lpText = L"&Copy";   break;
        case IDM_PASTE:  lpText = L"&Paste";  break;
        case IDM_DELETE: lpText = L"De&lete"; break;
        default:         lpText = L"";        break;
        }
    }

    AppendMenuW(hPopup, flags, id, lpText);
}

void NbShowRichEditContextMenu(HWND hEdit, LPARAM lParam)
{
    POINT pt;
    POINT ptClient;
    POINTL ptl;
    HMENU hPopup;
    HMENU hEditMenu;
    HWND hOwner;
    UINT cmd;
    LRESULT charIndex;
    int selStart = 0;
    int selEnd = 0;
    BOOL hasSelection;
    BOOL clickInSelection;
    BOOL readOnly;
    BOOL canUndo;
    BOOL canPaste;

    if (hEdit == NULL)
        return;

    if (GetFocus() != hEdit)
        SetFocus(hEdit);

    // lParam == -1: menu requested from the keyboard (Shift+F10/Apps). Uses caret.
    if (lParam == (LPARAM)-1)
    {
        POINT ptCaret = { 0, 0 };

        GetCaretPos(&ptCaret);
        pt = ptCaret;
        ClientToScreen(hEdit, &pt);
    }
    else
    {
        pt.x = (short)LOWORD(lParam);
        pt.y = (short)HIWORD(lParam);
    }

    ptClient = pt;
    ScreenToClient(hEdit, &ptClient);

    GetEditSelection(hEdit, &selStart, &selEnd);
    hasSelection = (selEnd > selStart);

    // A click inside the selection keeps the selection; outside, it moves the
    // caret (Notepad convention).
    ptl.x = ptClient.x;
    ptl.y = ptClient.y;
    charIndex = SendMessageW(hEdit, EM_CHARFROMPOS, 0, (LPARAM)&ptl);
    clickInSelection = hasSelection && charIndex >= 0 &&
                       charIndex >= (LRESULT)selStart && charIndex <= (LRESULT)selEnd;
    if (lParam != (LPARAM)-1 && !clickInSelection)
    {
        EditorPlaceCaretAtPoint(hEdit, ptClient);
        GetEditSelection(hEdit, &selStart, &selEnd);
        hasSelection = (selEnd > selStart);
    }

    readOnly = (GetWindowLongPtrW(hEdit, GWL_STYLE) & ES_READONLY) != 0;
    canUndo = (BOOL)SendMessageW(hEdit, EM_CANUNDO, 0, 0);
    canPaste = IsClipboardFormatAvailable(CF_UNICODETEXT) ||
               IsClipboardFormatAvailable(CF_TEXT);

    hPopup = CreatePopupMenu();
    if (hPopup == NULL)
        return;

    hEditMenu = NbFindSubmenuByCommand(g_hMenu, IDM_UNDO);

    NbAppendContextItem(hPopup, hEditMenu, IDM_UNDO,
                        MF_STRING | (canUndo ? 0 : MF_GRAYED));
    AppendMenuW(hPopup, MF_SEPARATOR, 0, NULL);
    NbAppendContextItem(hPopup, hEditMenu, IDM_CUT,
                        MF_STRING | ((hasSelection && !readOnly) ? 0 : MF_GRAYED));
    NbAppendContextItem(hPopup, hEditMenu, IDM_COPY,
                        MF_STRING | (hasSelection ? 0 : MF_GRAYED));
    NbAppendContextItem(hPopup, hEditMenu, IDM_PASTE,
                        MF_STRING | ((canPaste && !readOnly) ? 0 : MF_GRAYED));
    AppendMenuW(hPopup, MF_SEPARATOR, 0, NULL);
    NbAppendContextItem(hPopup, hEditMenu, IDM_DELETE,
                        MF_STRING | ((hasSelection && !readOnly) ? 0 : MF_GRAYED));

    hOwner = GetAncestor(hEdit, GA_ROOT);
    if (hOwner == NULL)
        hOwner = hEdit;

    SetForegroundWindow(hOwner);

    cmd = (UINT)TrackPopupMenu(hPopup,
                               TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY |
                               TPM_LEFTALIGN | TPM_TOPALIGN,
                               pt.x, pt.y, 0, hOwner, NULL);
    DestroyMenu(hPopup);

    if (cmd != 0)
        SendMessageW(g_hWndMain, WM_COMMAND, cmd, 0);
}

static LRESULT CALLBACK RichEditSubclassProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                             UINT_PTR uIdSubclass, DWORD_PTR dwRefData)
{
    LRESULT result;
    Document* pDoc = (Document*)dwRefData;

    (void)uIdSubclass;

    // The click that reactivates an inactive window must not be discarded by
    // RichEdit; MA_ACTIVATE makes the button reach the control and the caret be
    // placed at the clicked point on the first click.
    if (msg == WM_MOUSEACTIVATE)
        return MA_ACTIVATE;

    // RichEdit's own context menu (cut/copy/paste/delete).
    if (msg == WM_CONTEXTMENU)
    {
        NbShowRichEditContextMenu(hWnd, lParam);
        return 0;
    }

    // Shift and Ctrl alone: RichEdit uses Ctrl+Shift to change the paragraph
    // reading direction, which marked a clean file as modified. Shortcuts with
    // Shift/Ctrl query GetKeyState, so discarding the WM_KEYDOWN/WM_KEYUP of
    // these isolated keys does not affect them.
    if ((msg == WM_KEYDOWN || msg == WM_KEYUP) &&
        (wParam == VK_SHIFT || wParam == VK_CONTROL))
    {
        return 0;
    }

    // Ctrl+Shift is also the Windows shortcut to switch the keyboard language.
    // That switch is not an edit: if RichEdit marks the text as modified
    // because of it, the previous state is restored.
    if (msg == WM_INPUTLANGCHANGE)
    {
        BOOL wasModified = (BOOL)SendMessageW(hWnd, EM_GETMODIFY, 0, 0);

        result = DefSubclassProc(hWnd, msg, wParam, lParam);

        if (!wasModified && SendMessageW(hWnd, EM_GETMODIFY, 0, 0))
        {
            SendMessageW(hWnd, EM_SETMODIFY, FALSE, 0);
            RefreshModifiedUi(hWnd);
        }

        return result;
    }

    // Overwrite mode: the typed character replaces the one under the caret.
    if (msg == WM_CHAR && pDoc != NULL && NbDoc(pDoc)->bOverwrite)
    {
        // Normal path: replace in a single operation and drop the WM_CHAR.
        if (EditorTryOverwriteChar(hWnd, (WCHAR)wParam))
            return 0;

        EditorHandleOverwriteChar(hWnd, (WCHAR)wParam);
    }

    // RichEdit recreates the caret on focus and on font change; the Overwrite
    // block format must be reapplied afterwards.
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == WM_SETFONT)
        EditorResetCaretShape();

    if (msg == WM_LBUTTONDOWN)
    {
        POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
        int selStart = 0;
        int selEnd = 0;

        SetFocus(hWnd);
        result = DefSubclassProc(hWnd, msg, wParam, lParam);

        // RichEdit selects the word on double click (WM_LBUTTONDBLCLK) and the
        // whole paragraph/line on triple click (3rd WM_LBUTTONDOWN). Moving the
        // caret here would do EM_SETSEL(collapsed) and destroy that selection,
        // so only reposition when the click left no selection (plain caret).
        GetEditSelection(hWnd, &selStart, &selEnd);
        if ((GetKeyState(VK_SHIFT) & 0x8000) == 0 && selStart == selEnd)
            EditorPlaceCaretAtPoint(hWnd, pt);

        // RichEdit just recreated the caret at the clicked point: reapply the
        // Overwrite block.
        EditorUpdateCaretShape(hWnd);

        return result;
    }

    if (msg == WM_COPY)
    {
        EditorCopyToClipboard(hWnd, FALSE);
        return 0;
    }

    if (msg == WM_CUT)
    {
        EditorCopyToClipboard(hWnd, TRUE);
        return 0;
    }

    if (msg == WM_PASTE)
    {
        EditorPasteFromClipboard(hWnd);
        return 0;
    }

    if (msg == WM_KEYDOWN)
    {
        BOOL ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        BOOL alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        BOOL shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

        if (ctrl && !alt && !shift)
        {
            if (wParam == 'C')
            {
                EditorCopyToClipboard(hWnd, FALSE);
                return 0;
            }
            if (wParam == 'X')
            {
                EditorCopyToClipboard(hWnd, TRUE);
                return 0;
            }
            if (wParam == 'V')
            {
                EditorPasteFromClipboard(hWnd);
                return 0;
            }
        }
    }

    if (msg == WM_KEYDOWN && EditorHandleKeyDown(hWnd, wParam))
    {
        // Delete (and indentation Backspace) are handled by us: RichEdit has
        // already finished, so the caret can lose the highlight style.
        if (wParam == VK_DELETE || wParam == VK_BACK)
            EditorResetCaretStyle(hWnd);
        return 0;
    }

    result = DefSubclassProc(hWnd, msg, wParam, lParam);

    // Native Delete/Ctrl+Delete act on WM_KEYDOWN; native Backspace acts on
    // WM_CHAR (8, or 127 with Ctrl). In both cases the caret is only recomputed
    // by RichEdit at the end of the message, so the reset comes after it.
    if ((msg == WM_KEYDOWN && wParam == VK_DELETE) ||
        (msg == WM_CHAR && (wParam == 8 || wParam == 127)))
    {
        EditorResetCaretStyle(hWnd);
    }

    // Native Enter (without auto-indent or at the start of an empty line)
    // recreates the caret as a bar at the end of the message; in Overwrite it
    // must go back to the underline.
    if (pDoc != NULL && NbDoc(pDoc)->bOverwrite &&
        ((msg == WM_KEYDOWN && wParam == VK_RETURN) ||
         (msg == WM_CHAR && wParam == L'\r')))
    {
        EditorUpdateCaretShape(hWnd);
    }

    // Arrows/Home/End/PgUp/PgDn trying to move past the start/end of the text:
    // RichEdit recreates the caret as a bar (Insert) even in Overwrite. Reapply
    // the underline shape, which is a custom caret (CreateCaret).
    if (pDoc != NULL && NbDoc(pDoc)->bOverwrite && msg == WM_KEYDOWN &&
        (wParam == VK_LEFT || wParam == VK_RIGHT || wParam == VK_UP ||
         wParam == VK_DOWN || wParam == VK_HOME || wParam == VK_END ||
         wParam == VK_PRIOR || wParam == VK_NEXT))
    {
        EditorUpdateCaretShape(hWnd);
    }

    if (msg == WM_SETFOCUS)
    {
        EditorPlaceCaretAtClick(hWnd);
        EditorUpdateCaretShape(hWnd);
    }

    if (msg == WM_SETFONT)
    {
        // WM_SETFONT changes the default format: reapply the text color.
        EditorApplyTextColorTo(hWnd);
        EditorUpdateCaretShape(hWnd);
    }

    if (msg == WM_KEYUP || msg == WM_LBUTTONUP)
    {
        if (DocFromEdit(hWnd) == g_pActiveDoc)
        {
            UpdateStatusBar();
            InvalidateLineNumbers();
        }
    }

    // Ctrl+wheel changes the zoom of this RichEdit only: replicate to other tabs.
    if (msg == WM_MOUSEWHEEL && (LOWORD(wParam) & MK_CONTROL) != 0 &&
        DocFromEdit(hWnd) == g_pActiveDoc)
    {
        EditorSyncZoomFrom(hWnd);
    }

    if (msg == WM_VSCROLL || msg == WM_MOUSEWHEEL)
        InvalidateLineNumbers();

    // Scrolling and zoom make RichEdit recreate the caret.
    if (msg == WM_VSCROLL || msg == WM_HSCROLL || msg == WM_MOUSEWHEEL)
        EditorUpdateCaretShape(hWnd);

    if ((msg == WM_VSCROLL || msg == WM_HSCROLL || msg == WM_MOUSEWHEEL) &&
        pDoc != NULL && pDoc == g_pActiveDoc)
    {
        EditorScheduleUniversalHighlight(pDoc);
    }

    // RichEdit reflows the newly inserted line on Enter and recreates the thin
    // caret after DefSubclassProc; in Overwrite the caret must return to the
    // underline after each paint, otherwise the thin bar "comes back" visually
    // until the user types.
    if (msg == WM_PAINT && pDoc != NULL)
    {
        if (NbDoc(pDoc)->bOverwrite)
            EditorUpdateCaretShape(hWnd);
        EditorPaintEmptyLineHighlight(hWnd, pDoc);
    }

    return result;
}

// ---------------------------------------------------------------------------
// Silences the RichEdit beeps.
//
// SES_ALLOWBEEPS does not cover the "no-op" beep (moving the caret before the
// start or after the end of the text): Msftedit calls MessageBeep, imported by
// delay-load. Here the delay-load entry is replaced by a stub that does
// nothing. This silences the component without intercepting key by key.
// ---------------------------------------------------------------------------
typedef struct
{
    DWORD grAttrs, rvaDLLName, rvaHmod, rvaIAT, rvaINT, rvaBoundIAT,
          rvaUnloadIAT, dwTimeStamp;
} NbDelayDescr;

static BOOL WINAPI NbQuietMessageBeep(DWORD uType)
{
    (void)uType;
    return TRUE;
}

static void NbSilenceRichEditBeeps(void)
{
    static BOOL s_done = FALSE;
    HMODULE hLib;
    BYTE* base;
    PIMAGE_DOS_HEADER dos;
    PIMAGE_NT_HEADERS nt;
    DWORD rvaDir;
    NbDelayDescr* d;

    if (s_done)
        return;
    s_done = TRUE;

    hLib = GetModuleHandleW(L"Msftedit.dll");
    if (hLib == NULL)
        return;

    base = (BYTE*)hLib;
    dos = (PIMAGE_DOS_HEADER)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return;

    nt = (PIMAGE_NT_HEADERS)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return;

    rvaDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT].VirtualAddress;
    if (rvaDir == 0)
        return;

    for (d = (NbDelayDescr*)(base + rvaDir);
         d->rvaDLLName || d->rvaIAT || d->rvaINT; ++d)
    {
        PIMAGE_THUNK_DATA pInt;
        PIMAGE_THUNK_DATA pIat;
        int i;

        if (d->rvaINT == 0)
            continue;

        pInt = (PIMAGE_THUNK_DATA)(base + d->rvaINT);
        pIat = (PIMAGE_THUNK_DATA)(base + (d->rvaIAT ? d->rvaIAT : d->rvaINT));

        for (i = 0; pInt[i].u1.AddressOfData != 0; ++i)
        {
            PIMAGE_IMPORT_BY_NAME pName;
            DWORD oldProt;

            if (IMAGE_SNAP_BY_ORDINAL(pInt[i].u1.Ordinal))
                continue;

            pName = (PIMAGE_IMPORT_BY_NAME)(base + pInt[i].u1.AddressOfData);
            if (lstrcmpA((LPCSTR)pName->Name, "MessageBeep") != 0)
                continue;

            if (VirtualProtect(&pIat[i].u1.Function, sizeof(void*), PAGE_READWRITE, &oldProt))
            {
                pIat[i].u1.Function = (ULONG_PTR)NbQuietMessageBeep;
                VirtualProtect(&pIat[i].u1.Function, sizeof(void*), oldProt, &oldProt);
            }
        }
    }
}

HWND NbCreateRichEdit(Document* pDoc)
{
    DWORD style = WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL |
                  ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL |
                  ES_NOHIDESEL | ES_WANTRETURN;

    HWND hEdit = CreateWindowExW(WS_EX_CLIENTEDGE, GetRichEditClass(), L"",
                                 style, 0, 0, 0, 0,
                                 g_hWndMain, (HMENU)(INT_PTR)ID_EDIT,
                                 g_hInstance, NULL);
    if (hEdit == NULL)
        return NULL;

    // Msftedit is already loaded: silence the delay-load MessageBeep.
    NbSilenceRichEditBeeps();

    EditorApplyWordWrapTo(hEdit, g_settings.wordWrap);
    SendMessageW(hEdit, EM_SETEDITSTYLE, SES_EXTENDBACKCOLOR, SES_EXTENDBACKCOLOR);
    // Keep the documented flag off (covers any beep that still passes through
    // EM_SETEDITSTYLE). The real source of the navigation beep is MessageBeep,
    // handled above.
    SendMessageW(hEdit, EM_SETEDITSTYLE, 0, SES_ALLOWBEEPS);

    SendMessageW(hEdit, EM_SETLIMITTEXT, MAX_EDIT_BUFFER, 0);
    SendMessageW(hEdit, EM_SETUNDOLIMIT, 1000, 0);
    SendMessageW(hEdit, EM_SETEVENTMASK, 0, ENM_CHANGE | ENM_SELCHANGE | ENM_SCROLL);
    SetWindowSubclass(hEdit, RichEditSubclassProc, 1, (DWORD_PTR)pDoc);

    if (g_hFont != NULL)
        SendMessageW(hEdit, WM_SETFONT, (WPARAM)g_hFont, TRUE);

    EditorApplyTextColorTo(hEdit);
    EditorApplyTabWidthTo(hEdit);
    EditorApplyGlobalZoomTo(hEdit);

    return hEdit;
}

// ===========================================================================
// Insert/Overwrite mode (Insert key). The state lives in NbDocState::bOverwrite.
// In Overwrite the caret becomes an underline (as in old editors): it has the
// width of the character under the caret and the same thickness as the Insert
// bar, at the base of the line. The typed character replaces that character;
// in Insert it goes back to the thin bar.
// ===========================================================================
static HWND s_hCaretOwner = NULL;   // editor whose caret was recreated here
static int  s_caretWidth  = 0;
static int  s_caretHeight = 0;

// Forgets the recreated caret: RichEdit rebuilds its own caret on focus and on
// font change, so the shape must be reapplied afterwards.
void EditorResetCaretShape(void)
{
    s_hCaretOwner = NULL;
    s_caretWidth = 0;
    s_caretHeight = 0;
}

static int GetNormalCaretWidth(void)
{
    DWORD width = 0;

    if (!SystemParametersInfoW(SPI_GETCARETWIDTH, 0, &width, 0) || width < 1)
        width = 1;

    return (int)width;
}

// Caret width/height and its vertical offset inside the line. In Overwrite the
// width is that of the character under the caret (a space at the end of the
// line, in Tab or at the end of the text), the height is the thickness of the
// Insert bar, and the offset moves the underline to the base of the line.
static BOOL GetCaretMetrics(HWND hEdit, int caret, BOOL bOverwrite,
                            int* pWidth, int* pHeight, int* pYOffset)
{
    int lineHeight;

    HDC hdc;
    HGDIOBJ oldFont;
    TEXTMETRICW tm = {};
    SIZE size = {};
    WCHAR chars[2] = {};
    int count = 1;
    BOOL bRealChar = TRUE;
    int zoomNum = 0;
    int zoomDen = 0;

    // With zoom (Ctrl+wheel) the text is drawn at another scale; without this
    // the caret kept the font size at 100%.
    SendMessageW(hEdit, EM_GETZOOM, (WPARAM)&zoomNum, (LPARAM)&zoomDen);
    if (zoomNum <= 0 || zoomDen <= 0)
    {
        zoomNum = 1;
        zoomDen = 1;
    }

    hdc = GetDC(hEdit);
    if (hdc == NULL)
        return FALSE;

    oldFont = SelectObject(hdc, g_hFont != NULL ? (HGDIOBJ)g_hFont
                                                : GetStockObject(SYSTEM_FIXED_FONT));
    GetTextMetricsW(hdc, &tm);

    if (bOverwrite)
    {
        chars[0] = GetEditCharAt(hEdit, caret);

        if (chars[0] >= 0xD800 && chars[0] <= 0xDBFF)
        {
            chars[1] = GetEditCharAt(hEdit, caret + 1);
            if (chars[1] >= 0xDC00 && chars[1] <= 0xDFFF)
                count = 2;
        }

        if (chars[0] < L' ')    // includes end of text (NUL), CR, LF and Tab
        {
            chars[0] = L' ';
            count = 1;
            bRealChar = FALSE;
        }

        GetTextExtentPoint32W(hdc, chars, count, &size);
        *pWidth = size.cx > 1 ? (int)size.cx : (int)tm.tmAveCharWidth;
        *pWidth = MulDiv(*pWidth, zoomNum, zoomDen);

        // The exact on-screen width of the character (already with zoom) and the
        // distance between it and the next one, when both are on the same line.
        if (bRealChar)
        {
            POINT p1 = {};
            POINT p2 = {};

            SendMessageW(hEdit, EM_POSFROMCHAR, (WPARAM)&p1, caret);
            SendMessageW(hEdit, EM_POSFROMCHAR, (WPARAM)&p2, caret + count);
            if (p2.y == p1.y && p2.x > p1.x)
                *pWidth = p2.x - p1.x;
        }
    }
    else
    {
        *pWidth = GetNormalCaretWidth();
    }

    lineHeight = MulDiv((int)tm.tmHeight, zoomNum, zoomDen);

    if (bOverwrite)
    {
        // Underline: same thickness as the Insert vertical bar (does not scale
        // with zoom, like the bar), flush to the base of the line.
        *pHeight = GetNormalCaretWidth();
        if (*pHeight > lineHeight)
            *pHeight = lineHeight;
        *pYOffset = lineHeight - *pHeight;
    }
    else
    {
        *pHeight = lineHeight;
        *pYOffset = 0;
    }

    SelectObject(hdc, oldFont);
    ReleaseDC(hEdit, hdc);

    return *pWidth > 0 && *pHeight > 0;
}

void EditorUpdateCaretShape(HWND hEdit)
{
    Document* pDoc;
    POINT pt = {};
    int start;
    int end;
    int width;
    int height;
    int yOffset = 0;
    BOOL bOverwrite;

    if (hEdit == NULL || GetFocus() != hEdit)
        return;

    pDoc = DocFromEdit(hEdit);
    if (pDoc == NULL)
        return;

    bOverwrite = NbDoc(pDoc)->bOverwrite;
    if (!bOverwrite && s_hCaretOwner != hEdit)
        return;

    // With text selected there is no visible caret.
    GetEditSelection(hEdit, &start, &end);
    if (start != end)
        return;

    if (!GetCaretMetrics(hEdit, start, bOverwrite, &width, &height, &yOffset))
        return;

    // This IF prevented the caret from being reapplied when the user typed
    // consecutive letters of the same physical size; that is why it is disabled.
    /*
    if (s_hCaretOwner == hEdit && s_caretWidth == width && s_caretHeight == height)
        return;
    */

    SendMessageW(hEdit, EM_POSFROMCHAR, (WPARAM)&pt, start);
    pt.y += yOffset;    // Overwrite: underline at the base of the line

    // Area where the caret may appear: the intersection of the formatting
    // rectangle and the client area. With zoom or scrolling the character can
    // be at or outside the edge, and a caret at that position was drawn over
    // the scrollbar and other areas.
    BOOL bVisible;
    {
        RECT rcView = {};
        RECT rcClient = {};

        SendMessageW(hEdit, EM_GETRECT, 0, (LPARAM)&rcView);
        GetClientRect(hEdit, &rcClient);
        IntersectRect(&rcView, &rcView, &rcClient);

        bVisible = pt.x >= rcView.left && pt.x < rcView.right &&
                   pt.y >= rcView.top && pt.y + height <= rcView.bottom;

        // At the right edge the block is shortened so it does not overflow the area.
        if (bVisible && pt.x + width > rcView.right)
            width = rcView.right - pt.x;
        if (width < 1)
            width = 1;
    }

    // CreateCaret destroys RichEdit's previous caret and recreates it with our size
    if (!CreateCaret(hEdit, NULL, width, height))
        return;

    // Outside the visible area the caret stays created, but hidden and without
    // position, until the character comes back into view (the timer reapplies it
    // when scrolling changes).
    if (!bVisible)
    {
        s_hCaretOwner = hEdit;
        s_caretWidth = width;
        s_caretHeight = height;
        return;
    }

    SetCaretPos(pt.x, pt.y);
    ShowCaret(hEdit);

    if (bOverwrite)
    {
        s_hCaretOwner = hEdit;
        s_caretWidth = width;
        s_caretHeight = height;
    }
    else
    {
        EditorResetCaretShape();
    }
}

// Overwrite mode: replace the character under the caret with the typed one in a
// SINGLE operation, without selecting first and without letting RichEdit handle
// the WM_CHAR. Previously, selecting the character + inserting produced a
// stream of notifications and repaints (line highlight, caret, line numbers),
// and the screen flickered.
// Returns TRUE when the character was handled here (the WM_CHAR must be
// dropped); FALSE lets the old/default path act (surrogate pairs, control
// characters, active selection, end of line or text).
BOOL EditorTryOverwriteChar(HWND hEdit, WCHAR ch)
{
    WCHAR current;
    WCHAR text[2] = {};
    CHARRANGE cr;
    NMHDR nm = {};
    HWND hParent;
    DWORD oldMask;
    int start;
    int end;
    int length = 1;
    int id;

    if (GetWindowLongPtrW(hEdit, GWL_STYLE) & ES_READONLY)
        return FALSE;

    if (ch < L' ' || ch == 0x7F)
        return FALSE;

    if (ch >= 0xD800 && ch <= 0xDFFF)
        return FALSE;

    GetEditSelection(hEdit, &start, &end);
    if (start != end)
        return FALSE;

    current = GetEditCharAt(hEdit, start);
    if (current == L'\0' || current == L'\r' || current == L'\n')
        return FALSE;

    if (current >= 0xD800 && current <= 0xDBFF)
    {
        WCHAR next = GetEditCharAt(hEdit, start + 1);
        if (next >= 0xDC00 && next <= 0xDFFF)
            length = 2;
    }

    text[0] = ch;
    cr.cpMin = start;
    cr.cpMax = start + length;

    // No notifications during the replacement: RichEdit does not tell the main
    // window about the half-updated text/selection. They are sent once at the end.
    oldMask = (DWORD)SendMessageW(hEdit, EM_SETEVENTMASK, 0, 0);
    SendMessageW(hEdit, EM_EXSETSEL, 0, (LPARAM)&cr);
    SendMessageW(hEdit, EM_REPLACESEL, TRUE, (LPARAM)text);
    SendMessageW(hEdit, EM_SETEVENTMASK, 0, (LPARAM)oldMask);
    SendMessageW(hEdit, EM_SCROLLCARET, 0, 0);

    hParent = GetParent(hEdit);
    if (hParent != NULL)
    {
        id = GetDlgCtrlID(hEdit);

        SendMessageW(hParent, WM_COMMAND, MAKEWPARAM(id, EN_CHANGE), (LPARAM)hEdit);

        nm.hwndFrom = hEdit;
        nm.idFrom = (UINT_PTR)id;
        nm.code = EN_SELCHANGE;
        SendMessageW(hParent, WM_NOTIFY, (WPARAM)id, (LPARAM)&nm);
    }

    return TRUE;
}

// Called before RichEdit processes a typed character in Overwrite mode: selects
// the character under the caret so the typed one replaces it. At the end of the
// line or text nothing is selected (normal insert).
void EditorHandleOverwriteChar(HWND hEdit, WCHAR ch)
{
    WCHAR current;
    int start;
    int end;
    int length = 1;

    if (GetWindowLongPtrW(hEdit, GWL_STYLE) & ES_READONLY)
        return;

    if (ch < L' ' || ch == 0x7F)
        return;

    // The second half of a surrogate pair completes the pair already typed.
    if (ch >= 0xDC00 && ch <= 0xDFFF)
        return;

    GetEditSelection(hEdit, &start, &end);
    if (start != end)
        return;

    current = GetEditCharAt(hEdit, start);
    if (current == L'\0' || current == L'\r' || current == L'\n')
        return;

    if (current >= 0xD800 && current <= 0xDBFF)
    {
        WCHAR next = GetEditCharAt(hEdit, start + 1);
        if (next >= 0xDC00 && next <= 0xDFFF)
            length = 2;
    }

    SendMessageW(hEdit, EM_SETSEL, start, start + length);
}

// ===========================================================================
// Current-line highlight: blank-line band + painting through ITextRange (TOM).
// ===========================================================================

// TRUE when the caret line (with a collapsed caret) contains only end-of-line
// characters and spaces/tabs - that is, it is visually an empty line (includes
// the last, virtual line).
BOOL EditorLineAtCaretIsBlank(HWND hEdit)
{
    TEXTRANGEW tr = {};
    WCHAR szBuf[32];
    GETTEXTLENGTHEX gtl = {};
    int textLen;
    int selStart;
    int selEnd;
    int para;
    int start;
    int end;
    int got;
    int i;

    if (hEdit == NULL)
        return FALSE;

    GetEditSelection(hEdit, &selStart, &selEnd);
    if (selEnd != selStart)
        return FALSE;

    gtl.flags = GTL_DEFAULT | GTL_NUMCHARS;
    gtl.codepage = 1200;
    textLen = (int)SendMessageW(hEdit, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
    if (textLen < 0)
        textLen = 0;

    para = EditorGetParagraphNumber(hEdit, selEnd);
    start = EditorGetParagraphStart(hEdit, selEnd);
    end = EditorGetParagraphStartByNumber(hEdit, para + 1);

    if (end <= start)
        // virtual paragraph at the end of the text (GetParagraphStartByNumber
        // returns 0 beyond the last line)
        return TRUE;

    if (end - start > (int)ARRAYSIZE(szBuf) - 1)
        return FALSE;

    tr.chrg.cpMin = start;
    tr.chrg.cpMax = end;
    tr.lpstrText = szBuf;

    got = (int)SendMessageW(hEdit, EM_GETTEXTRANGE, 0, (LPARAM)&tr);
    if (got <= 0)
        return FALSE;

    for (i = 0; i < got; ++i)
    {
        if (szBuf[i] != L'\r' && szBuf[i] != L'\n' &&
            szBuf[i] != L' ' && szBuf[i] != L'\t')
            return FALSE;
    }

    return TRUE;
}

// TRUE if the range [start,end) contains only spaces/tabs/line breaks (empty
// line). Unlike EditorLineAtCaretIsBlank, it does not require a collapsed
// caret: so an empty line is also recognized during a selection (Shift+Down).
static BOOL EditorRangeIsBlank(HWND hEdit, int start, int end)
{
    TEXTRANGEW tr = {};
    WCHAR szBuf[256];
    int got;
    int i;

    if (hEdit == NULL)
        return FALSE;
    if (end <= start)
        return TRUE;
    if (end - start > (int)ARRAYSIZE(szBuf) - 1)
        return FALSE;

    tr.chrg.cpMin = start;
    tr.chrg.cpMax = end;
    tr.lpstrText = szBuf;

    got = (int)SendMessageW(hEdit, EM_GETTEXTRANGE, 0, (LPARAM)&tr);
    if (got <= 0)
        return FALSE;

    for (i = 0; i < got; ++i)
    {
        if (szBuf[i] != L'\r' && szBuf[i] != L'\n' &&
            szBuf[i] != L' ' && szBuf[i] != L'\t')
            return FALSE;
    }

    return TRUE;
}

// Rectangle of the visual line that contains chPos, in client coordinates.
// Uses the text position (not the current caret) so an already-painted band can
// be recalculated after scrolling or editing.
BOOL EditorLineRectAt(HWND hEdit, int chPos, RECT* prc)
{
    int zoomNum = 1;
    int zoomDen = 1;
    POINT pt = {};
    RECT rcView = {};
    HDC hdc = NULL;
    HGDIOBJ oldFont = NULL;
    TEXTMETRICW tm = {};
    int lineHeight;

    if (prc == NULL || hEdit == NULL)
        return FALSE;

    SendMessageW(hEdit, EM_POSFROMCHAR, (WPARAM)&pt, chPos);

    // Same caret height calculation as the block caret.
    SendMessageW(hEdit, EM_GETZOOM, (WPARAM)&zoomNum, (LPARAM)&zoomDen);
    if (zoomNum <= 0 || zoomDen <= 0)
    {
        zoomNum = 1;
        zoomDen = 1;
    }

    hdc = GetDC(hEdit);
    if (hdc == NULL)
        return FALSE;
    oldFont = SelectObject(hdc, g_hFont != NULL ? (HGDIOBJ)g_hFont
                                                  : GetStockObject(SYSTEM_FIXED_FONT));
    GetTextMetricsW(hdc, &tm);
    SelectObject(hdc, oldFont);
    ReleaseDC(hEdit, hdc);

    lineHeight = MulDiv((int)tm.tmHeight, zoomNum, zoomDen);
    if (lineHeight < 1)
        lineHeight = 1;

    SendMessageW(hEdit, EM_GETRECT, 0, (LPARAM)&rcView);

    if (rcView.left >= rcView.right || rcView.top >= rcView.bottom)
        return FALSE;
    if (pt.y >= rcView.bottom || pt.y + lineHeight <= rcView.top)
        return FALSE;

    prc->left = rcView.left;
    prc->right = rcView.right;
    prc->top = pt.y;
    prc->bottom = pt.y + lineHeight;
    if (prc->bottom > rcView.bottom)
        prc->bottom = rcView.bottom;
    if (prc->top < rcView.top)
        prc->top = rcView.top;

    return TRUE;
}

// Rectangle of the caret line when it is empty; FALSE otherwise.
BOOL EditorBlankLineRect(HWND hEdit, RECT* prc)
{
    int selStart = 0;
    int selEnd = 0;

    if (prc == NULL || hEdit == NULL)
        return FALSE;
    if (!EditorLineAtCaretIsBlank(hEdit))
        return FALSE;

    GetEditSelection(hEdit, &selStart, &selEnd);
    return EditorLineRectAt(hEdit, selEnd, prc);
}

// Current-line highlight through a rectangle drawn AFTER RichEdit's WM_PAINT,
// used when the caret line has no character besides the line ending (e.g.: new
// document, line created with Enter in the middle of the document, last empty
// line): there is no character for the normal formatting path to paint.
void EditorPaintEmptyLineHighlight(HWND hEdit, Document* pDoc)
{
    RECT rc = {};
    HDC hdc = NULL;
    static HBRUSH s_brushHighlight = NULL;

    if (!g_settings.highlightCurrentLine)
        return;
    if (hEdit == NULL || pDoc == NULL)
        return;
    if (pDoc != g_pActiveDoc)
        return;

    if (!EditorBlankLineRect(hEdit, &rc))
        return;

    {
        int selStart = 0;
        int selEnd = 0;

        GetEditSelection(hEdit, &selStart, &selEnd);

        // If WM_PAINT arrived before the line-change notification, the old band
        // is still on screen. Schedule its cleanup before changing the recorded
        // position.
        if (NbDoc(pDoc)->bBlankHighlightPainted && NbDoc(pDoc)->blankHighlightPos != selEnd)
        {
            RECT rcOld = {};

            if (EditorLineRectAt(hEdit, NbDoc(pDoc)->blankHighlightPos, &rcOld))
                InvalidateRect(hEdit, &rcOld, FALSE);
            InvalidateRect(hEdit, &NbDoc(pDoc)->rcBlankHighlight, FALSE);
        }

        NbDoc(pDoc)->blankHighlightPos = selEnd;
    }

    if (s_brushHighlight == NULL)
        s_brushHighlight = CreateSolidBrush(NOTBAD_HIGHLIGHT_COLOR);

    hdc = GetDC(hEdit);
    if (hdc == NULL)
        return;
    HideCaret(hEdit);
    FillRect(hdc, &rc, s_brushHighlight);
    ShowCaret(hEdit);
    ReleaseDC(hEdit, hdc);

    NbDoc(pDoc)->rcBlankHighlight = rc;
    NbDoc(pDoc)->bBlankHighlightPainted = TRUE;
}

// Paints (or restores) the highlighted-line span: background
// NOTBAD_HIGHLIGHT_COLOR and text NOTBAD_ACTIVE_TEXT_COLOR; normal = automatic
// background and NOTBAD_TEXT_COLOR text.
void EditorSetTextRangeBackColor(ITextRange* pRange, long color)
{
    ITextFont* pFont = NULL;

    if (pRange == NULL)
        return;

    if (SUCCEEDED(pRange->GetFont(&pFont)) && pFont != NULL)
    {
        pFont->SetBackColor(color);
        pFont->Release();
    }
}

static void EditorSetTextRangeForeColor(ITextRange* pRange, long color)
{
    ITextFont* pFont = NULL;

    if (pRange == NULL)
        return;

    if (SUCCEEDED(pRange->GetFont(&pFont)) && pFont != NULL)
    {
        pFont->SetForeColor(color);
        pFont->Release();
    }
}

void EditorPaintLineRange(ITextRange* pRange, BOOL bActive)
{
    EditorSetTextRangeBackColor(pRange, bActive ? (long)NOTBAD_HIGHLIGHT_COLOR : (long)tomAutoColor);
    EditorSetTextRangeForeColor(pRange, bActive ? (long)NOTBAD_ACTIVE_TEXT_COLOR : (long)NOTBAD_TEXT_COLOR);
}

// Same for the selected span, text color only. The selected-text background is
// drawn by RichEdit itself (system selection color): painting that background
// as a character format conflicts with the selection drawing and left marked
// and unmarked parts on the same line.
void EditorPaintSelectionRange(ITextRange* pRange, BOOL bActive)
{
    EditorSetTextRangeForeColor(pRange, bActive ? (long)NOTBAD_ACTIVE_TEXT_COLOR : (long)NOTBAD_TEXT_COLOR);
}

// Reapplies the active colors on the highlighted line and on the selection. Used
// when something (font change, default color) returned all text to gray.
void EditorReassertActiveTextColor(Document* pDoc)
{
    if (pDoc == NULL)
        return;

    EditorPaintLineRange(NbDoc(pDoc)->pHighlightRange, TRUE);
    EditorPaintSelectionRange(NbDoc(pDoc)->pSelectionRange, TRUE);
}

// ===========================================================================
// Code highlighting.
// ===========================================================================
static BOOL s_bUpdatingHighlight = FALSE;

static ITextDocument* EditorGetTextDocument(HWND hEdit)
{
    IRichEditOle* pOle = NULL;
    ITextDocument* pTextDoc = NULL;

    if (hEdit == NULL)
        return NULL;

    if (SendMessageW(hEdit, EM_GETOLEINTERFACE, 0, (LPARAM)&pOle) && pOle != NULL)
    {
        if (FAILED(pOle->QueryInterface(__uuidof(ITextDocument), (void**)&pTextDoc)))
            pTextDoc = NULL;
        pOle->Release();
    }

    return pTextDoc;
}

// Active end of the selection (the one moved by the mouse/Shift+arrows). In a
// selection made bottom-up it is the start, not the end; the highlighted line
// follows that end. EM_EXGETSEL only reports min/max.
static int EditorGetActiveEnd(HWND hEdit, int selStart, int selEnd)
{
    ITextDocument* pTextDoc;
    ITextSelection* pSel = NULL;
    long flags = 0;
    int active = selEnd;

    if (selEnd <= selStart)
        return selEnd;

    pTextDoc = EditorGetTextDocument(hEdit);
    if (pTextDoc == NULL)
        return selEnd;

    if (SUCCEEDED(pTextDoc->GetSelection(&pSel)) && pSel != NULL)
    {
        if (SUCCEEDED(pSel->GetFlags(&flags)) && (flags & tomSelStartActive))
            active = selStart;
        pSel->Release();
    }

    pTextDoc->Release();
    return active;
}

// Document text color: NOTBAD_TEXT_COLOR becomes the RichEdit default color
// (applies to loaded and typed text). WM_SETFONT also changes the default
// format, so this runs after it. Does not touch undo, the modified state or
// notifications.
void EditorApplyTextColorTo(HWND hEdit)
{
    CHARFORMATW cf = {};
    ITextDocument* pTextDoc;
    DWORD oldMask;
    BOOL modified;

    if (hEdit == NULL)
        return;

    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_COLOR;
    cf.crTextColor = NOTBAD_TEXT_COLOR;   // dwEffects = 0: no CFE_AUTOCOLOR

    pTextDoc = EditorGetTextDocument(hEdit);
    oldMask = (DWORD)SendMessageW(hEdit, EM_SETEVENTMASK, 0, 0);
    modified = (BOOL)SendMessageW(hEdit, EM_GETMODIFY, 0, 0);

    if (pTextDoc != NULL)
        pTextDoc->Undo(tomSuspend, NULL);

    SendMessageW(hEdit, EM_SETCHARFORMAT, SCF_DEFAULT, (LPARAM)&cf);
    SendMessageW(hEdit, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&cf);

    // SCF_ALL also covered the highlighted line and the selection.
    EditorReassertActiveTextColor(DocFromEdit(hEdit));

    if (pTextDoc != NULL)
    {
        pTextDoc->Undo(tomResume, NULL);
        pTextDoc->Release();
    }

    SendMessageW(hEdit, EM_SETMODIFY, modified, 0);
    SendMessageW(hEdit, EM_SETEVENTMASK, 0, oldMask);
}

void EditorClearCurrentLineHighlight(Document* pDoc)
{
    ITextDocument* pTextDoc;
    DWORD oldMask;
    BOOL modified;
    HWND hEdit;

    if (pDoc == NULL || pDoc->hEdit == NULL || s_bUpdatingHighlight)
        return;

    // The text is about to be replaced: the stored lengths are no longer valid.
    NbDoc(pDoc)->fgPrevSelLen = 0;
    NbDoc(pDoc)->fgPrevTextLen = -1;

    if (NbDoc(pDoc)->pHighlightRange == NULL && NbDoc(pDoc)->pSelectionRange == NULL)
        return;

    if (!IsWindow(pDoc->hEdit))
    {
        if (NbDoc(pDoc)->pHighlightRange != NULL)
            NbDoc(pDoc)->pHighlightRange->Release();
        if (NbDoc(pDoc)->pSelectionRange != NULL)
            NbDoc(pDoc)->pSelectionRange->Release();
        NbDoc(pDoc)->pHighlightRange = NULL;
        NbDoc(pDoc)->pSelectionRange = NULL;
        return;
    }

    s_bUpdatingHighlight = TRUE;
    hEdit = pDoc->hEdit;
    pTextDoc = EditorGetTextDocument(hEdit);
    oldMask = (DWORD)SendMessageW(hEdit, EM_SETEVENTMASK, 0, 0);
    modified = (BOOL)SendMessageW(hEdit, EM_GETMODIFY, 0, 0);

    if (pTextDoc != NULL)
        pTextDoc->Undo(tomSuspend, NULL);

    if (NbDoc(pDoc)->pSelectionRange != NULL)
    {
        EditorPaintSelectionRange(NbDoc(pDoc)->pSelectionRange, FALSE);
        NbDoc(pDoc)->pSelectionRange->Release();
        NbDoc(pDoc)->pSelectionRange = NULL;
    }

    if (NbDoc(pDoc)->pHighlightRange != NULL)
    {
        EditorPaintLineRange(NbDoc(pDoc)->pHighlightRange, FALSE);
        NbDoc(pDoc)->pHighlightRange->Release();
        NbDoc(pDoc)->pHighlightRange = NULL;
    }

    if (pTextDoc != NULL)
    {
        pTextDoc->Undo(tomResume, NULL);
        pTextDoc->Release();
    }

    SendMessageW(hEdit, EM_SETMODIFY, modified, 0);
    SendMessageW(hEdit, EM_SETEVENTMASK, 0, oldMask);
    s_bUpdatingHighlight = FALSE;
}

// Bounds [start, end) of an ITextRange; FALSE if null or empty.
static BOOL EditorRangeBounds(ITextRange* pRange, long* pStart, long* pEnd)
{
    *pStart = 0;
    *pEnd = 0;

    if (pRange == NULL)
        return FALSE;

    if (FAILED(pRange->GetStart(pStart)) || FAILED(pRange->GetEnd(pEnd)))
    {
        *pStart = 0;
        *pEnd = 0;
        return FALSE;
    }

    return *pEnd > *pStart;
}

// Symmetric difference of two ranges [a1,a2) and [b1,b2): returns up to 2
// ranges in out (start/end pairs) and the count.
static int EditorSymDiff(long a1, long a2, long b1, long b2, long out[4])
{
    BOOL aEmpty = a2 <= a1;
    BOOL bEmpty = b2 <= b1;
    int n = 0;

    if (aEmpty && bEmpty)
        return 0;

    if (aEmpty)
    {
        out[0] = b1;
        out[1] = b2;
        return 1;
    }

    if (bEmpty)
    {
        out[0] = a1;
        out[1] = a2;
        return 1;
    }

    if (a2 <= b1 || b2 <= a1)
    {
        out[0] = a1;
        out[1] = a2;
        out[2] = b1;
        out[3] = b2;
        return 2;
    }

    if (a1 != b1)
    {
        out[2 * n] = a1 < b1 ? a1 : b1;
        out[2 * n + 1] = a1 < b1 ? b1 : a1;
        ++n;
    }

    if (a2 != b2)
    {
        out[2 * n] = a2 < b2 ? a2 : b2;
        out[2 * n + 1] = a2 < b2 ? b2 : a2;
        ++n;
    }

    return n;
}

// Paints [a,b) according to the desired state of each character: highlighted
// line (background + active text) > selection (active text) > normal. The span
// is cut at the line (ls,le) and selection (ss,se) borders so each piece gets a
// single color.
static void EditorParseAndHighlightRange(ITextDocument* pTextDoc, ITextRange* pWordRange, const std::wstring& text, long startOffset, size_t scanLen, size_t applyFrom);
static void EditorRecolorHighlightSpan(ITextDocument* pTextDoc, long start, long end);

static void EditorPaintSpan(ITextDocument* pTextDoc, long a, long b,
                            long ls, long le, long ss, long se)
{
    long cuts[6];
    long v[4];
    int n = 0;
    int i;
    int j;

    if (b <= a)
        return;

    v[0] = ls;
    v[1] = le;
    v[2] = ss;
    v[3] = se;

    cuts[n++] = a;
    for (i = 0; i < 4; ++i)
    {
        if (v[i] > a && v[i] < b)
            cuts[n++] = v[i];
    }
    cuts[n++] = b;

    for (i = 1; i < n; ++i)
    {
        long key = cuts[i];

        for (j = i - 1; j >= 0 && cuts[j] > key; --j)
            cuts[j + 1] = cuts[j];
        cuts[j + 1] = key;
    }

    for (i = 0; i + 1 < n; ++i)
    {
        ITextRange* pRange = NULL;
        long x = cuts[i];
        long y = cuts[i + 1];

        if (y <= x)
            continue;

        if (SUCCEEDED(pTextDoc->Range(x, y, &pRange)) && pRange != NULL)
        {
            if (x >= ls && x < le)
            {
                EditorPaintLineRange(pRange, TRUE);
            }
            else if (x >= ss && x < se)
            {
                EditorSetTextRangeBackColor(pRange, (long)tomAutoColor);
                EditorPaintSelectionRange(pRange, TRUE);
            }
            else
            {
                EditorPaintLineRange(pRange, FALSE);
                // Restores the gray of the span that left the line/selection and
                // reapplies the color of words that still match a Highlight rule.
                EditorRecolorHighlightSpan(pTextDoc, x, y);
            }
            pRange->Release();
        }
    }
}

// Fast path: the text did not change, only the highlighted line and/or the
// selection. Instead of erasing and repainting the whole selection on every
// mouse movement (which made the screen flicker), only the characters entering
// or leaving the selection/line are repainted, each one only once, already in
// its final color.
// (ls,le) = new highlighted line (0,0 if off); (ss,se) = new selection (empty
// if none). The tracking ITextRanges are swapped without painting.
static void EditorMoveActiveColors(HWND hEdit, Document* pDoc,
                                   long ls, long le, long ss, long se)
{
    ITextDocument* pTextDoc = EditorGetTextDocument(hEdit);
    ITextRange* pRange = NULL;
    long ols = 0, ole = 0, oss = 0, ose = 0;
    long d[4];
    int n;
    int i;
    BOOL hadSel;
    DWORD oldMask;
    BOOL modified;

    if (pTextDoc == NULL)
        return;

    oldMask = (DWORD)SendMessageW(hEdit, EM_SETEVENTMASK, 0, 0);
    modified = (BOOL)SendMessageW(hEdit, EM_GETMODIFY, 0, 0);
    pTextDoc->Undo(tomSuspend, NULL);

    hadSel = NbDoc(pDoc)->pSelectionRange != NULL;
    EditorRangeBounds(NbDoc(pDoc)->pHighlightRange, &ols, &ole);
    EditorRangeBounds(NbDoc(pDoc)->pSelectionRange, &oss, &ose);

    n = EditorSymDiff(oss, ose, ss, se, d);
    for (i = 0; i < n; ++i)
        EditorPaintSpan(pTextDoc, d[2 * i], d[2 * i + 1], ls, le, ss, se);

    n = EditorSymDiff(ols, ole, ls, le, d);
    for (i = 0; i < n; ++i)
        EditorPaintSpan(pTextDoc, d[2 * i], d[2 * i + 1], ls, le, ss, se);

    if (NbDoc(pDoc)->pHighlightRange != NULL)
    {
        NbDoc(pDoc)->pHighlightRange->Release();
        NbDoc(pDoc)->pHighlightRange = NULL;
    }
    if (NbDoc(pDoc)->pSelectionRange != NULL)
    {
        NbDoc(pDoc)->pSelectionRange->Release();
        NbDoc(pDoc)->pSelectionRange = NULL;
    }

    if (le > ls && SUCCEEDED(pTextDoc->Range(ls, le, &pRange)) && pRange != NULL)
    {
        NbDoc(pDoc)->pHighlightRange = pRange;
        pRange = NULL;
    }
    if (se > ss && SUCCEEDED(pTextDoc->Range(ss, se, &pRange)) && pRange != NULL)
    {
        NbDoc(pDoc)->pSelectionRange = pRange;
        pRange = NULL;
    }

    // Selection undone: the insertion point must not keep the "marked" format
    // (see step 5 of EditorUpdateCurrentLineHighlight).
    if (hadSel && se <= ss)
    {
        ITextSelection* pSel = NULL;

        if (SUCCEEDED(pTextDoc->GetSelection(&pSel)) && pSel != NULL)
        {
            EditorPaintLineRange(pSel, le > ls);
            pSel->Release();
        }
    }

    pTextDoc->Undo(tomResume, NULL);
    pTextDoc->Release();

    SendMessageW(hEdit, EM_SETMODIFY, modified, 0);
    SendMessageW(hEdit, EM_SETEVENTMASK, 0, oldMask);
}

// Universal look-behind highlighting. Three rules, all local:
//   1) word immediately before '(', '[' or '{'  -> BOLD (what executes/names)
//   2) word immediately before an isolated '='   -> BOLD + ITALIC (what is defined)
//   3) word immediately before an isolated ':'   -> ITALIC (property/key, e.g. CSS)
// The range [0, applyFrom) is only look-behind context and receives no style.

static BOOL EditorIsWordChar(wchar_t ch)
{
    return iswalnum(ch) || ch == L'_' || ch == L'-';
}

// Word immediately before pos. Skips spaces and tabs and, if skipLineBreaks, also
// CR/LF. Discards: nothing before, a non-word character (e.g.: ") {"), an
// isolated '-' and pure or signed numbers ("123", "-45", but not "meu-id-123").
// Returns TRUE with the word in [*pStart, *pEnd).
static BOOL EditorFindWordBefore(const std::wstring& text, size_t pos, BOOL skipLineBreaks, int* pStart, int* pEnd)
{
    int idx;
    int wordEnd;
    int wordStart;
    int digitCount = 0;
    BOOL isPureNumber = TRUE;

    if (pos == 0 || pos > text.length())
        return FALSE;

    idx = (int)pos - 1;
    while (idx >= 0 && (text[idx] == L' ' || text[idx] == L'\t' ||
                        (skipLineBreaks && (text[idx] == L'\r' || text[idx] == L'\n'))))
    {
        --idx;
    }

    if (idx < 0)
        return FALSE;

    wordEnd = idx + 1;
    wordStart = idx;
    while (wordStart >= 0 && EditorIsWordChar(text[wordStart]))
        --wordStart;
    ++wordStart;

    // The immediately preceding character is not a word character: avoids false
    // positives such as ") {".
    if (wordStart >= wordEnd)
        return FALSE;

    // An isolated hyphen is not a word.
    if (wordStart + 1 == wordEnd && text[wordStart] == L'-')
        return FALSE;

    // Number guard: "123" and "-45" are discarded; "meu-id-123" is not.
    for (int k = wordStart; k < wordEnd; ++k)
    {
        if (iswdigit(text[k]))
            ++digitCount;
        else if (text[k] == L'-' && k == wordStart)
            continue;
        else
        {
            isPureNumber = FALSE;
            break;
        }
    }
    if (isPureNumber && digitCount > 0)
        return FALSE;

    *pStart = wordStart;
    *pEnd = wordEnd;
    return TRUE;
}

// An isolated '=' is assignment/definition. Excluded is everything a glued
// neighbor turns into another operator: ==, ===, !=, !==, <=, >=, <=>, =>, =~,
// +=, -=, *=, /=, %=, &=, |=, ^=, .=, ??=, :=, <<=, >>=. What comes after may be
// any other character ("x=-1", "x=!y", "x=&y" are still assignments).
static BOOL EditorIsPlainAssign(const std::wstring& text, size_t i)
{
    wchar_t prev = (i > 0) ? text[i - 1] : 0;
    wchar_t next = (i + 1 < text.length()) ? text[i + 1] : 0;

    if (prev != 0 && wcschr(L"=!<>+-*/%&|^~?:.", prev) != NULL)
        return FALSE;
    if (next == L'=' || next == L'>' || next == L'~')
        return FALSE;

    return TRUE;
}

// '=' preceded by a compound assignment operator prefix. Returns the prefix
// length (0 = isolated '=' or comparison). Covers only assignments:
// +=, -=, *=, /=, %=, :=, .=, @=, **=, //=, ??=, <<=, >>=, ..= and >>>=.
// Comparisons/logic (==, ===, !=, !==, <=, >=, <=>, =>, =~) and the &, | and ^
// operators (AND/OR/XOR), used in comparisons, are excluded.
static int EditorCompoundAssignPrefixLen(const std::wstring& text, size_t i)
{
    wchar_t prev;
    wchar_t prev2;
    wchar_t prev3;
    wchar_t next;

    if (i == 0 || i >= text.length())
        return 0;

    prev = text[i - 1];
    prev2 = (i > 1) ? text[i - 2] : 0;
    prev3 = (i > 2) ? text[i - 3] : 0;
    next = (i + 1 < text.length()) ? text[i + 1] : 0;

    if (next == L'=' || next == L'>' || next == L'~')
        return 0;

    switch (prev)
    {
    case L'+': return 1;                       // +=
    case L'-': return 1;                       // -=
    case L'%': return 1;                       // %=
    case L':': return 1;                       // :=
    case L'@': return 1;                       // @=
    case L'.': return (prev2 == L'.') ? 2 : 1; // ..= or .=
    case L'*': return (prev2 == L'*') ? 2 : 1; // **= or *=
    case L'/': return (prev2 == L'/') ? 2 : 1; // //= or /=
    case L'?': return (prev2 == L'?') ? 2 : 0; // ??=
    case L'<': return (prev2 == L'<') ? 2 : 0; // <<= (<= excluded)
    case L'>':
        if (prev2 != L'>')
            return 0;                          // >= excluded
        return (prev3 == L'>') ? 3 : 2;        // >>>= or >>=
    }

    return 0;
}

// An isolated ':' is a key/value separator ("color: red", "min-width: 600px",
// "nome: x"). Excluded: "::" (Foo::bar, a::before), ":=", "?:" (Elvis), ":/" and
// ":\\" (http://, C:\\path). Times such as "12:30" fall into the number guard.
static BOOL EditorIsPlainColon(const std::wstring& text, size_t i)
{
    wchar_t prev = (i > 0) ? text[i - 1] : 0;
    wchar_t next = (i + 1 < text.length()) ? text[i + 1] : 0;

    if (prev == L':' || prev == L'?')
        return FALSE;
    if (next == L':' || next == L'=' || next == L'/' || next == L'\\')
        return FALSE;

    return TRUE;
}

// Style of each rule, in the same order as the NbHighlightRule enum (notbad.h).
static LPCWSTR s_highlightRuleStyle[NB_HL_RULE_COUNT] =
{
#define NB_HL_RULE_STYLE(id, style) style,
    NB_HIGHLIGHT_RULES(NB_HL_RULE_STYLE)
#undef NB_HL_RULE_STYLE
};

// Converts "bold|italic|underline|strikethrough" into the NB_HL_STYLE_* mask.
static DWORD NbParseHighlightStyle(LPCWSTR pszStyle)
{
    std::wstring spec(pszStyle != NULL ? pszStyle : L"");
    DWORD mask = NB_HL_STYLE_NONE;
    size_t pos = 0;

    while (pos <= spec.length())
    {
        size_t sep = spec.find(L'|', pos);
        size_t end = (sep == std::wstring::npos) ? spec.length() : sep;
        std::wstring token = spec.substr(pos, end - pos);
        size_t first = token.find_first_not_of(L" \t");
        size_t last = token.find_last_not_of(L" \t");

        if (first != std::wstring::npos)
            token = token.substr(first, last - first + 1);
        else
            token.clear();

        if (token == L"bold")
            mask |= NB_HL_STYLE_BOLD;
        else if (token == L"italic")
            mask |= NB_HL_STYLE_ITALIC;
        else if (token == L"underline")
            mask |= NB_HL_STYLE_UNDERLINE;
        else if (token == L"strikethrough")
            mask |= NB_HL_STYLE_STRIKE;

        if (sep == std::wstring::npos)
            break;
        pos = sep + 1;
    }

    return mask;
}

// Applies the rule style mask to the word range.
static void NbApplyHighlightStyle(ITextRange* pWordRange, int rule)
{
    DWORD mask;
    ITextFont* pFont = NULL;

    if (pWordRange == NULL || rule < 0 || rule >= NB_HL_RULE_COUNT)
        return;

    mask = NbParseHighlightStyle(s_highlightRuleStyle[rule]);

    if (SUCCEEDED(pWordRange->GetFont(&pFont)) && pFont != NULL)
    {
        pFont->SetBold((mask & NB_HL_STYLE_BOLD) ? tomTrue : tomFalse);
        pFont->SetItalic((mask & NB_HL_STYLE_ITALIC) ? tomTrue : tomFalse);
        pFont->SetUnderline((mask & NB_HL_STYLE_UNDERLINE) ? tomSingle : tomNone);
        pFont->SetStrikeThrough((mask & NB_HL_STYLE_STRIKE) ? tomTrue : tomFalse);
        pFont->SetForeColor(NOTBAD_CODE_HIGHLIGHT_TEXT_COLOR);
        pFont->Release();
    }
}

static void EditorParseAndHighlightRange(ITextDocument* pTextDoc, ITextRange* pWordRange, const std::wstring& text, long startOffset, size_t scanLen, size_t applyFrom)
{
    if (pTextDoc == NULL || pWordRange == NULL || scanLen == 0)
        return;

    for (size_t i = 0; i < scanLen; ++i)
    {
        wchar_t ch = text[i];
        BOOL skipLineBreaks;
        int wordStart = 0;
        int wordEnd = 0;
        int prefixLen = 0;
        int rule = -1;

        if (i < applyFrom)
            continue;

        if (ch == L'(' || ch == L'[' || ch == L'{')
        {
            skipLineBreaks = TRUE;   // allows "class Foo\n{" and "else\n{"
            rule = NB_HL_RULE_BEFORE_OPEN;
        }
        else if (ch == L'=')
        {
            if (EditorIsPlainAssign(text, i))
            {
                skipLineBreaks = FALSE;  // "= x" at line start does not take the previous line
                rule = NB_HL_RULE_ASSIGN;
            }
            else if ((prefixLen = EditorCompoundAssignPrefixLen(text, i)) > 0)
            {
                // Compound (:=, +=, ..=, <<=...): same rule as '=',
                // but look-behind starts before the whole operator.
                skipLineBreaks = FALSE;
                rule = NB_HL_RULE_ASSIGN;
            }
            else
            {
                continue;
            }
        }
        else if (ch == L':' && EditorIsPlainColon(text, i))
        {
            skipLineBreaks = FALSE;
            rule = NB_HL_RULE_COLON;
        }
        else
        {
            continue;
        }

        if (!EditorFindWordBefore(text, (int)i - prefixLen, skipLineBreaks, &wordStart, &wordEnd))
            continue;

        pWordRange->SetRange(startOffset + (long)wordStart, startOffset + (long)wordEnd);
        NbApplyHighlightStyle(pWordRange, rule);
    }
}

// Reapplies the style (mainly the color) of the highlighted words in [start,end).
// Used when a span becomes inactive again (left the line/selection) or when the
// cleanup returned the text to gray. Reads the text from the paragraph start so
// look-behind has context, but only applies from 'start'.
static void EditorRecolorHighlightSpan(ITextDocument* pTextDoc, long start, long end)
{
    ITextRange* pRange = NULL;
    ITextRange* pWordRange = NULL;
    long paraStart = start;
    long moved = 0;
    BSTR bstrText = NULL;

    if (pTextDoc == NULL || end <= start || !g_settings.codeHighlighting)
        return;

    if (FAILED(pTextDoc->Range(start, start, &pRange)) || pRange == NULL)
        return;
    pRange->StartOf(tomParagraph, 0, &moved);
    pRange->GetStart(&paraStart);
    pRange->Release();

    if (paraStart < 0 || paraStart > start)
        paraStart = start;

    if (FAILED(pTextDoc->Range(paraStart, end, &pRange)) || pRange == NULL)
        return;

    if (SUCCEEDED(pRange->GetText(&bstrText)) && bstrText != NULL)
    {
        std::wstring text(bstrText);

        if (SUCCEEDED(pTextDoc->Range(0, 0, &pWordRange)) && pWordRange != NULL)
        {
            EditorParseAndHighlightRange(pTextDoc, pWordRange, text, paraStart,
                                         text.length(), (size_t)(start - paraStart));
            pWordRange->Release();
        }
        SysFreeString(bstrText);
    }

    pRange->Release();
}

// Runs the minimalist linear scan on the modified line.
// Bolds words immediately followed by (, [ or {, bold+italic those followed by
// an isolated =, and italic-only those followed by an isolated :.
static void EditorApplyUniversalHighlight(ITextDocument* pTextDoc, long start, long end)
{
    if (pTextDoc == NULL || end <= start)
        return;

    ITextRange* pRange = NULL;
    if (FAILED(pTextDoc->Range(start, end, &pRange)) || pRange == NULL)
        return;

    BSTR bstrText = NULL;
    if (SUCCEEDED(pRange->GetText(&bstrText)) && bstrText != NULL)
    {
        std::wstring text(bstrText);
        
        ITextRange* pWordRange = NULL;
        if (SUCCEEDED(pTextDoc->Range(0, 0, &pWordRange)) && pWordRange != NULL)
        {
            // Runs the exact same logic, limited to the current line scope
            EditorParseAndHighlightRange(pTextDoc, pWordRange, text, start, text.length(), 0);
            pWordRange->Release();
        }
        SysFreeString(bstrText);
    }
    pRange->Release();
}

// ---------------------------------------------------------------------------
// Viewport highlighting: only the visible area + margin is formatted or
// cleared. The rest of the document is handled when it enters the screen.
// ---------------------------------------------------------------------------
#define CODE_HIGHLIGHT_CHUNK_LINES   200
#define CODE_HIGHLIGHT_TIMER_MS      40

static Document* s_pCodeHighlightDoc = NULL;

static void EditorClearSelectionStyle(ITextDocument* pTextDoc);
static void EditorRefreshInsertionPoint(HWND hEdit, int caret);
static BOOL EditorApplyViewportHighlight(Document* pDoc);

void EditorCancelUniversalHighlightFor(Document* pDoc)
{
    if (s_pCodeHighlightDoc == NULL)
        return;
    if (pDoc != NULL && s_pCodeHighlightDoc != pDoc)
        return;

    s_pCodeHighlightDoc = NULL;

    if (g_hWndMain != NULL)
        KillTimer(g_hWndMain, NOTBAD_CODE_HIGHLIGHT_TIMER);
}

void EditorCancelUniversalHighlight(void)
{
    EditorCancelUniversalHighlightFor(NULL);
}

void EditorScheduleUniversalHighlight(Document* pDoc)
{
    if (pDoc == NULL || pDoc->hEdit == NULL || !IsWindow(pDoc->hEdit))
        return;

    if (pDoc != g_pActiveDoc)
        return;

    if (!g_settings.codeHighlighting && !NbDoc(pDoc)->bCodeHighlightNeedsClean)
        return;

    s_pCodeHighlightDoc = pDoc;

    if (g_hWndMain != NULL)
        SetTimer(g_hWndMain, NOTBAD_CODE_HIGHLIGHT_TIMER, CODE_HIGHLIGHT_TIMER_MS, NULL);
}

void EditorRestartUniversalHighlight(Document* pDoc, BOOL bClear)
{
    if (pDoc == NULL)
        return;

    EditorCancelUniversalHighlightFor(pDoc);

    NbDoc(pDoc)->bCodeHighlightParaValid = FALSE;
    NbDoc(pDoc)->bCodeHighlightParaDirty = TRUE;
    NbDoc(pDoc)->bCodeHighlightViewValid = FALSE;
    NbDoc(pDoc)->bCodeHighlightSynced = TRUE;

    if (bClear || !g_settings.codeHighlighting)
        NbDoc(pDoc)->bCodeHighlightNeedsClean = TRUE;

    EditorScheduleUniversalHighlight(pDoc);
}

// Reanalyzes the highlight state of a document that just received focus.
// Toggling highlighting (Ctrl+Shift+K) only processes the active document; the
// others are marked as not synced and adjust here when the tab becomes visible
// again.
void EditorSyncUniversalHighlight(Document* pDoc)
{
    if (pDoc == NULL || pDoc->hEdit == NULL || !IsWindow(pDoc->hEdit))
        return;

    if (!NbDoc(pDoc)->bCodeHighlightSynced)
    {
        EditorRestartUniversalHighlight(pDoc, !g_settings.codeHighlighting);
        return;
    }

    EditorScheduleUniversalHighlight(pDoc);
}

void EditorInvalidateUniversalHighlight(Document* pDoc)
{
    if (pDoc == NULL)
        return;

    // Edit state: only the current paragraph (and the previous one, when a line
    // break changes look-behind) is redone immediately by
    // EditorUpdateCurrentLineHighlight. Typing does not schedule the viewport; the
    // visible block is only reformatted when the screen actually changes (scroll,
    // resize, zoom, tab switch) or on a batch edit (paste, cut, undo).
    NbDoc(pDoc)->bCodeHighlightParaDirty = TRUE;

    // After the edit the absolute bounds of the viewport cache no longer
    // correspond to the text; the next viewport update recalculates.
    NbDoc(pDoc)->bCodeHighlightViewValid = FALSE;
}

static BOOL EditorGetViewportRange(HWND hEdit, int* pVisibleStart, int* pVisibleEnd,
                                   int* pStart, int* pEnd)
{
    RECT rc;
    POINT pt;
    GETTEXTLENGTHEX gtl = { GTL_DEFAULT | GTL_NUMCHARS, 1200 };
    int textLen;
    int first;
    int last;
    int visStart;
    int visEnd;
    int start;
    int end;
    IRichEditOle* pOle = NULL;
    ITextDocument* pTextDoc = NULL;
    ITextRange* pRange = NULL;

    if (hEdit == NULL || pVisibleStart == NULL || pVisibleEnd == NULL ||
        pStart == NULL || pEnd == NULL)
    {
        return FALSE;
    }

    *pVisibleStart = 0;
    *pVisibleEnd = 0;
    *pStart = 0;
    *pEnd = 0;

    textLen = (int)SendMessageW(hEdit, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
    if (textLen <= 0)
        return FALSE;

    SendMessageW(hEdit, EM_GETRECT, 0, (LPARAM)&rc);
    if (rc.right <= rc.left || rc.bottom <= rc.top)
        return FALSE;

    pt.x = rc.left;
    pt.y = rc.top;
    first = (int)SendMessageW(hEdit, EM_CHARFROMPOS, 0, (LPARAM)&pt);
    if (first < 0 || first > textLen)
        first = 0;

    pt.x = rc.right - 1;
    pt.y = rc.bottom - 1;
    last = (int)SendMessageW(hEdit, EM_CHARFROMPOS, 0, (LPARAM)&pt);
    if (last < 0 || last >= textLen)
        last = textLen - 1;
    if (last < first)
        last = first;

    visStart = first;
    visEnd = last + 1;
    start = visStart;
    end = visEnd;

    if (SendMessageW(hEdit, EM_GETOLEINTERFACE, 0, (LPARAM)&pOle) && pOle != NULL)
    {
        if (SUCCEEDED(pOle->QueryInterface(__uuidof(ITextDocument), (void**)&pTextDoc)) &&
            pTextDoc != NULL)
        {
            long value = 0;
            long moved = 0;

            if (SUCCEEDED(pTextDoc->Range(first, first, &pRange)) && pRange != NULL)
            {
                if (SUCCEEDED(pRange->Move(tomLine, -CODE_HIGHLIGHT_CHUNK_LINES, &moved)) &&
                    SUCCEEDED(pRange->StartOf(tomParagraph, 0, &moved)))
                {
                    pRange->GetStart(&value);
                    if (value >= 0 && value <= first)
                        start = (int)value;
                }
                pRange->Release();
                pRange = NULL;
            }

            if (SUCCEEDED(pTextDoc->Range(last, last, &pRange)) && pRange != NULL)
            {
                moved = 0;
                value = 0;
                if (SUCCEEDED(pRange->Move(tomLine, CODE_HIGHLIGHT_CHUNK_LINES, &moved)) &&
                    SUCCEEDED(pRange->EndOf(tomParagraph, 0, &moved)))
                {
                    pRange->GetEnd(&value);
                    if (value > last && value <= textLen + 1)
                        end = (int)value;
                }
                pRange->Release();
            }

            pTextDoc->Release();
        }
        pOle->Release();
    }

    if (start < 0)
        start = 0;
    if (end > textLen + 1)
        end = textLen + 1;
    if (end <= start)
        end = start + 1;

    *pVisibleStart = visStart;
    *pVisibleEnd = visEnd;
    *pStart = start;
    *pEnd = end;
    return TRUE;
}

static void EditorClearRangeStyle(ITextDocument* pTextDoc, int start, int end)
{
    ITextRange* pRange = NULL;

    if (pTextDoc == NULL || end <= start)
        return;

    if (SUCCEEDED(pTextDoc->Range(start, end, &pRange)) && pRange != NULL)
    {
        ITextFont* pFont = NULL;

        if (SUCCEEDED(pRange->GetFont(&pFont)) && pFont != NULL)
        {
            pFont->SetBold(tomFalse);
            pFont->SetItalic(tomFalse);
            pFont->SetUnderline(tomNone);
            pFont->SetStrikeThrough(tomFalse);
            pFont->SetForeColor(NOTBAD_TEXT_COLOR);
            pFont->Release();
        }
        pRange->Release();
    }
}

// Unpaints code highlighting for the WHOLE document in a single operation
// (EM_SETCHARFORMAT SCF_ALL), instead of clearing in chunks on every scroll. It
// also clears the state that made the viewport re-clear forever.
static void EditorClearAllHighlight(Document* pDoc)
{
    HWND hEdit;
    ITextDocument* pTextDoc;
    CHARFORMAT2W cf = {};
    DWORD oldMask;
    BOOL modified;
    BOOL bVisible;
    int selStart;
    int selEnd;

    if (pDoc == NULL || pDoc->hEdit == NULL || !IsWindow(pDoc->hEdit))
        return;

    hEdit = pDoc->hEdit;

    // Clears the attributes applied by code highlighting (bold/italic/
    // underline/strike and color). The color goes back to NOTBAD_TEXT_COLOR; the
    // current-line/selection colors are reasserted right below.
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_BOLD | CFM_ITALIC | CFM_UNDERLINE | CFM_STRIKEOUT | CFM_COLOR;
    cf.dwEffects = 0;
    cf.crTextColor = NOTBAD_TEXT_COLOR;

    pTextDoc = EditorGetTextDocument(hEdit);
    oldMask = (DWORD)SendMessageW(hEdit, EM_SETEVENTMASK, 0, 0);
    modified = (BOOL)SendMessageW(hEdit, EM_GETMODIFY, 0, 0);
    bVisible = (GetWindowLongPtrW(hEdit, GWL_STYLE) & WS_VISIBLE) != 0;
    if (bVisible)
        SendMessageW(hEdit, WM_SETREDRAW, FALSE, 0);
    if (pTextDoc != NULL)
        pTextDoc->Undo(tomSuspend, NULL);

    SendMessageW(hEdit, EM_SETCHARFORMAT, SCF_DEFAULT, (LPARAM)&cf);
    SendMessageW(hEdit, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&cf);

    // The whole text is back to gray; reassert the current line/selection (which
    // are not part of code highlighting).
    EditorReassertActiveTextColor(pDoc);

    // Formatting the range does not update the cached format of the insertion
    // point: without this, text typed afterwards would remain bold/italic.
    GetEditSelection(hEdit, &selStart, &selEnd);
    if (selEnd <= selStart)
    {
        EditorClearSelectionStyle(pTextDoc);
        EditorRefreshInsertionPoint(hEdit, selStart);
    }

    if (pTextDoc != NULL)
    {
        pTextDoc->Undo(tomResume, NULL);
        pTextDoc->Release();
    }

    SendMessageW(hEdit, EM_SETMODIFY, modified, 0);
    SendMessageW(hEdit, EM_SETEVENTMASK, 0, oldMask);
    if (bVisible)
    {
        SendMessageW(hEdit, WM_SETREDRAW, TRUE, 0);
        RedrawWindow(hEdit, NULL, NULL, RDW_INVALIDATE | RDW_FRAME);
    }

    // State truly clean: without this the scheduler kept thinking a cleanup was
    // pending and reformatted the viewport on every scroll.
    NbDoc(pDoc)->bCodeHighlightNeedsClean = FALSE;
    NbDoc(pDoc)->bCodeHighlightParaValid = FALSE;
    NbDoc(pDoc)->bCodeHighlightParaDirty = FALSE;
    NbDoc(pDoc)->bCodeHighlightViewValid = FALSE;
    NbDoc(pDoc)->codeHighlightViewStart = 0;
    NbDoc(pDoc)->codeHighlightViewEnd = 0;
    NbDoc(pDoc)->codeHighlightViewFirstLine =
        (int)SendMessageW(hEdit, EM_GETFIRSTVISIBLELINE, 0, 0);
}

static BOOL EditorApplyViewportHighlight(Document* pDoc)
{
    int visStart;
    int visEnd;
    int start;
    int end;
    ITextDocument* pTextDoc;
    DWORD oldMask;
    BOOL modified;
    BOOL bVisible;
    BOOL wasParaDirty;
    int selStart;
    int selEnd;

    if (pDoc == NULL || pDoc->hEdit == NULL || !IsWindow(pDoc->hEdit))
        return FALSE;

    if (!EditorGetViewportRange(pDoc->hEdit, &visStart, &visEnd, &start, &end))
        return FALSE;

    // While the screen stays inside the already processed block, nothing to redo:
    // scrolling little by little cannot reapply the highlight on every step. The
    // edit state is not part of this: every edit clears ViewValid, so a range
    // marked valid is in fact up to date with the text.
    if (NbDoc(pDoc)->bCodeHighlightViewValid &&
        visStart >= NbDoc(pDoc)->codeHighlightViewStart &&
        visEnd <= NbDoc(pDoc)->codeHighlightViewEnd)
    {
        return FALSE;
    }

    pTextDoc = EditorGetTextDocument(pDoc->hEdit);
    if (pTextDoc == NULL)
        return FALSE;

    wasParaDirty = NbDoc(pDoc)->bCodeHighlightParaDirty;

    bVisible = (GetWindowLongPtrW(pDoc->hEdit, GWL_STYLE) & WS_VISIBLE) != 0;

    oldMask = (DWORD)SendMessageW(pDoc->hEdit, EM_SETEVENTMASK, 0, 0);
    modified = (BOOL)SendMessageW(pDoc->hEdit, EM_GETMODIFY, 0, 0);
    if (bVisible)
        SendMessageW(pDoc->hEdit, WM_SETREDRAW, FALSE, 0);
    pTextDoc->Undo(tomSuspend, NULL);

    EditorClearRangeStyle(pTextDoc, start, end);
    if (g_settings.codeHighlighting)
        EditorApplyUniversalHighlight(pTextDoc, start, end);

    // The cleanup returned the block to gray: reassert the current line/selection
    // (the color of words that are still highlighted was already reapplied above).
    EditorReassertActiveTextColor(pDoc);

    GetEditSelection(pDoc->hEdit, &selStart, &selEnd);

    // With an active selection, clearing the selection format would erase the
    // highlight just reapplied in the selected block (e.g.: Tab on a block).
    if (selEnd <= selStart)
        EditorClearSelectionStyle(pTextDoc);

    // When code highlighting is turned off the visible text returns to normal, but
    // RichEdit keeps the format in cache and the caret drawing of the insertion
    // point. Redo it from the already cleaned neighbor so the caret is not italic.
    if (!g_settings.codeHighlighting && wasParaDirty &&
        selEnd <= selStart && selStart >= start && selStart <= end)
    {
        EditorRefreshInsertionPoint(pDoc->hEdit, selStart);
    }

    pTextDoc->Undo(tomResume, NULL);
    pTextDoc->Release();

    SendMessageW(pDoc->hEdit, EM_SETMODIFY, modified, 0);
    SendMessageW(pDoc->hEdit, EM_SETEVENTMASK, 0, (LPARAM)oldMask);
    if (bVisible)
    {
        SendMessageW(pDoc->hEdit, WM_SETREDRAW, TRUE, 0);
        RedrawWindow(pDoc->hEdit, NULL, NULL, RDW_INVALIDATE | RDW_FRAME);
    }

    NbDoc(pDoc)->codeHighlightViewStart = start;
    NbDoc(pDoc)->codeHighlightViewEnd = end;
    NbDoc(pDoc)->codeHighlightViewFirstLine = (int)SendMessageW(pDoc->hEdit, EM_GETFIRSTVISIBLELINE, 0, 0);
    NbDoc(pDoc)->bCodeHighlightViewValid = TRUE;
    NbDoc(pDoc)->bCodeHighlightParaDirty = FALSE;
    NbDoc(pDoc)->bCodeHighlightParaValid = FALSE;

    return TRUE;
}

BOOL EditorProcessViewportHighlight(void)
{
    Document* pDoc = s_pCodeHighlightDoc;

    s_pCodeHighlightDoc = NULL;
    if (g_hWndMain != NULL)
        KillTimer(g_hWndMain, NOTBAD_CODE_HIGHLIGHT_TIMER);

    if (pDoc == NULL || pDoc->hEdit == NULL || !IsWindow(pDoc->hEdit))
        return FALSE;

    if (pDoc != g_pActiveDoc)
        return FALSE;

    if (!g_settings.codeHighlighting)
    {
        // Unpainting is a single operation over the whole document; after that the
        // flag is clean and new scrolls no longer reformat anything.
        if (NbDoc(pDoc)->bCodeHighlightNeedsClean)
            EditorClearAllHighlight(pDoc);
        return FALSE;
    }

    EditorApplyViewportHighlight(pDoc);
    return FALSE;
}

// Clears bold/italic from the typing format. Formatting a range does not update
// the cached format of the insertion point: without this, text typed after
// turning highlighting off (or clearing the highlight) would inherit the style
// of the word where the caret was. With a non-empty selection, it just repeats
// the cleanup.
static void EditorClearSelectionStyle(ITextDocument* pTextDoc)
{
    ITextSelection* pSel = NULL;
    ITextFont* pFont = NULL;

    if (pTextDoc == NULL)
        return;

    if (SUCCEEDED(pTextDoc->GetSelection(&pSel)) && pSel != NULL)
    {
        if (SUCCEEDED(pSel->GetFont(&pFont)) && pFont != NULL)
        {
            pFont->SetBold(tomFalse);
            pFont->SetItalic(tomFalse);
            pFont->SetUnderline(tomNone);
            pFont->SetStrikeThrough(tomFalse);
            pFont->Release();
        }
        pSel->Release();
    }
}

// Leaves the insertion format neutral before pasting. RichEdit inherits the
// insertion-point format, and the highlighted line (gray background + black
// text) used to appear in the pasted block for a moment.
void EditorResetTypingFormatForPaste(HWND hEdit)
{
    ITextDocument* pTextDoc;
    ITextSelection* pSel = NULL;
    ITextFont* pFont = NULL;
    DWORD oldMask;
    BOOL modified;

    pTextDoc = EditorGetTextDocument(hEdit);
    if (pTextDoc == NULL)
        return;

    oldMask = (DWORD)SendMessageW(hEdit, EM_SETEVENTMASK, 0, 0);
    modified = (BOOL)SendMessageW(hEdit, EM_GETMODIFY, 0, 0);
    pTextDoc->Undo(tomSuspend, NULL);

    if (SUCCEEDED(pTextDoc->GetSelection(&pSel)) && pSel != NULL)
    {
        if (SUCCEEDED(pSel->GetFont(&pFont)) && pFont != NULL)
        {
            pFont->SetBold(tomFalse);
            pFont->SetItalic(tomFalse);
            pFont->SetUnderline(tomNone);
            pFont->SetStrikeThrough(tomFalse);
            pFont->SetBackColor(tomAutoColor);
            pFont->SetForeColor(NOTBAD_TEXT_COLOR);
            pFont->Release();
        }
        pSel->Release();
    }

    pTextDoc->Undo(tomResume, NULL);
    pTextDoc->Release();
    SendMessageW(hEdit, EM_SETMODIFY, modified, 0);
    SendMessageW(hEdit, EM_SETEVENTMASK, 0, (LPARAM)oldMask);
}

// Makes RichEdit rebuild the insertion point: typing format and caret drawing.
// In Insert mode the caret is RichEdit's own, which draws it slanted when the
// insertion-point format is italic, and that drawing is only redone on a REAL
// selection change (changing the format through TOM is not enough). Selects the
// neighboring character and returns to the same point: the format then comes
// from the neighbor, which the highlight already left correct. The caller keeps
// EN_CHANGE/EN_SELCHANGE disabled, so nothing but RichEdit sees the intermediate
// selection.
static void EditorRefreshInsertionPoint(HWND hEdit, int caret)
{
    GETTEXTLENGTHEX gtl = {};
    int textLen;

    gtl.flags = GTL_DEFAULT | GTL_NUMCHARS;
    gtl.codepage = 1200;
    textLen = (int)SendMessageW(hEdit, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
    if (textLen <= 0)
        return;

    if (caret > 0)
        SendMessageW(hEdit, EM_SETSEL, (WPARAM)(caret - 1), (LPARAM)caret);
    else
        SendMessageW(hEdit, EM_SETSEL, (WPARAM)caret, (LPARAM)(caret + 1));

    SendMessageW(hEdit, EM_SETSEL, (WPARAM)caret, (LPARAM)caret);
}

// Restores the insertion point to the right state after an edit that deleted
// text (Delete/Backspace). Highlighting (EN_CHANGE) reformats the neighboring
// text, but that does not update the cached insertion-point format nor the caret
// drawing: without this call the caret stayed italic even without a highlighted
// word. The subclass calls it after RichEdit finishes the key. Only with
// highlighting on and an empty selection; it does not enter the undo history nor
// mark the document as modified.
void EditorResetCaretStyle(HWND hEdit)
{
    Document* pDoc;
    ITextDocument* pTextDoc;
    int selStart;
    int selEnd;
    DWORD oldMask;
    BOOL modified;

    if (hEdit == NULL || !g_settings.codeHighlighting)
        return;

    GetEditSelection(hEdit, &selStart, &selEnd);
    if (selEnd > selStart)
        return;

    pTextDoc = EditorGetTextDocument(hEdit);
    if (pTextDoc == NULL)
        return;

    pDoc = DocFromEdit(hEdit);

    oldMask = (DWORD)SendMessageW(hEdit, EM_SETEVENTMASK, 0, 0);
    modified = (BOOL)SendMessageW(hEdit, EM_GETMODIFY, 0, 0);
    pTextDoc->Undo(tomSuspend, NULL);

    // Typing format: never inherits the highlight of the word that was deleted.
    EditorClearSelectionStyle(pTextDoc);

    // RichEdit caret (Insert mode): rebuilds the format and drawing from the
    // neighboring text. In Overwrite the caret is ours (EditorUpdateCaretShape).
    if (pDoc == NULL || !NbDoc(pDoc)->bOverwrite)
        EditorRefreshInsertionPoint(hEdit, selStart);

    pTextDoc->Undo(tomResume, NULL);
    pTextDoc->Release();
    SendMessageW(hEdit, EM_SETMODIFY, modified, 0);
    SendMessageW(hEdit, EM_SETEVENTMASK, 0, (LPARAM)oldMask);
}

// Updates the highlighted line (background NOTBAD_HIGHLIGHT_COLOR) and the active
// text color: the highlighted line and the selection use NOTBAD_ACTIVE_TEXT_COLOR;
// the rest of the text uses NOTBAD_TEXT_COLOR. RichEdit has no own color for
// "selected text", so the color is applied to the span (ITextRange, like the
// highlight background) and returned to gray when the selection or line changes.
void EditorUpdateCurrentLineHighlight(HWND hEdit)
{
    Document* pDoc = DocFromEdit(hEdit);
    ITextDocument* pTextDoc;
    ITextRange* pRange = NULL;
    GETTEXTLENGTHEX gtl = {};
    int selStart;
    int selEnd;
    int caret;
    int para;
    int start;
    int nextStart;
    int end;
    int textLen;
    int storyEnd;
    int insLen;
    int lineCaret;
    int prevSelLen;
    BOOL needInsFix;
    BOOL grayedSel = FALSE;
    BOOL grayedLine = FALSE;
    int prevTextLen;
    BOOL wantLine;
    BOOL wantSel;
    BOOL lineSame;
    BOOL selSame;
    BOOL insInside;
    BOOL insSamePara;
    BOOL codeDirty;
    BOOL selectionMultiLine = FALSE;
    long oldStart = 0;
    long oldEnd = 0;
    DWORD oldMask;
    BOOL modified;

    if (hEdit == NULL || pDoc == NULL || s_bUpdatingHighlight)
        return;

    s_bUpdatingHighlight = TRUE;

    // The band painted by the blank-line highlight is not known by RichEdit:
    // invalidating it here makes the next WM_PAINT redraw with the current option
    // state, whether turning it on, off or leaving the line. The previous band
    // must also be invalidated, otherwise it stays stuck on screen after leaving
    // an empty line (RichEdit does not erase it by itself). With scrolling
    // (including word wrap) rcBlankHighlight is in old coordinates; so the old band
    // is recalculated from the text position.
    {
        RECT rcBlank = {};
        BOOL bBlank = EditorBlankLineRect(hEdit, &rcBlank);

        if (NbDoc(pDoc)->bBlankHighlightPainted)
        {
            RECT rcOld = {};

            if (EditorLineRectAt(hEdit, NbDoc(pDoc)->blankHighlightPos, &rcOld))
                InvalidateRect(hEdit, &rcOld, FALSE);

            // Safety net for when the layout/text changed so that the old position
            // no longer falls on the same visual line.
            InvalidateRect(hEdit, &NbDoc(pDoc)->rcBlankHighlight, FALSE);
            NbDoc(pDoc)->bBlankHighlightPainted = FALSE;
        }

        if (bBlank)
            InvalidateRect(hEdit, &rcBlank, FALSE);
    }

    GetEditSelection(hEdit, &selStart, &selEnd);
    caret = selEnd;
    lineCaret = EditorGetActiveEnd(hEdit, selStart, selEnd);

    // Rule: if the selection goes past the line where it started (occupies more
    // than one line, with or without word wrap), the current-line highlight is
    // temporarily disabled. It returns to normal when the selection goes back to
    // a single line or is undone.
    if (selEnd > selStart)
    {
        int firstPara = EditorGetParagraphNumber(hEdit, selStart);
        int lastPara = EditorGetParagraphNumber(hEdit, selEnd);

        // Compare by paragraph (logical line), not by visual line: with word wrap
        // the same logical line occupies several visual lines and the highlight
        // must continue while the selection does not change paragraph.
        if (firstPara != lastPara)
            selectionMultiLine = TRUE;
    }

    gtl.flags = GTL_DEFAULT | GTL_NUMCHARS;
    gtl.codepage = 1200;
    textLen = (int)SendMessageW(hEdit, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
    if (textLen < 0)
        textLen = 0;

    // Triple click: RichEdit selects the whole paragraph including the line break,
    // so the active end falls at the start of the next paragraph and the
    // current-line highlight (and the gutter block) jumped to the line below. In a
    // selection of exactly one whole paragraph, the reference becomes the selected
    // line itself.
    if (selEnd > selStart && lineCaret == selEnd)
    {
        int selParaStart = EditorGetParagraphStart(hEdit, selStart);

        if (selParaStart == selStart)
        {
            int selPara = EditorGetParagraphNumber(hEdit, selStart);
            int nextParaStart = EditorGetParagraphStartByNumber(hEdit, selPara + 1);

            if (nextParaStart == selEnd ||
                (nextParaStart <= 0 && selEnd >= textLen))
            {
                lineCaret = selStart;
            }
        }
    }

    EditorUpdateIndentBlock(hEdit, lineCaret, textLen);

    para = EditorGetParagraphNumber(hEdit, lineCaret);
    start = EditorGetParagraphStart(hEdit, lineCaret);
    nextStart = EditorGetParagraphStartByNumber(hEdit, para + 1);

    // RichEdit keeps a virtual final paragraph at position textLen. Painting that
    // mark with SES_EXTENDBACKCOLOR made the highlight background cover the whole
    // viewport when the window was resized. The last line is highlighted only on
    // the real text.
    storyEnd = textLen;
    end = nextStart > start ? nextStart : storyEnd;
    if (end > storyEnd)
        end = storyEnd;
    if (end < start)
        end = start;

    // Empty line (including with an active selection, e.g. Shift+Down over an
    // empty line): there is no visible character to receive the background. The
    // normal path would paint the paragraph mark and the background leaked to the
    // line below; so clear the range and let the manual drawing (when applicable)
    // handle the band.
    if (EditorRangeIsBlank(hEdit, start, end))
        end = start;

    wantLine = g_settings.highlightCurrentLine && !selectionMultiLine;
    wantSel = selEnd > selStart;

    lineSame = wantLine ? FALSE : (NbDoc(pDoc)->pHighlightRange == NULL);
    if (wantLine && NbDoc(pDoc)->pHighlightRange != NULL &&
        SUCCEEDED(NbDoc(pDoc)->pHighlightRange->GetStart(&oldStart)) &&
        SUCCEEDED(NbDoc(pDoc)->pHighlightRange->GetEnd(&oldEnd)) &&
        oldStart == start && oldEnd == end)
    {
        lineSame = TRUE;
    }

    selSame = wantSel ? FALSE : (NbDoc(pDoc)->pSelectionRange == NULL);
    if (wantSel && NbDoc(pDoc)->pSelectionRange != NULL &&
        SUCCEEDED(NbDoc(pDoc)->pSelectionRange->GetStart(&oldStart)) &&
        SUCCEEDED(NbDoc(pDoc)->pSelectionRange->GetEnd(&oldEnd)) &&
        oldStart == selStart && oldEnd == selEnd)
    {
        selSame = TRUE;
    }

    insLen = 0;
    if (NbDoc(pDoc)->fgPrevTextLen >= 0)
        insLen = (textLen - NbDoc(pDoc)->fgPrevTextLen) + NbDoc(pDoc)->fgPrevSelLen;
    if (insLen < 0)
        insLen = 0;
    if (insLen > caret)
        insLen = caret;

    // Only paints the inserted span as "active line" when it does not cross
    // paragraphs. Pasting a multi-line block cannot inherit the highlighted-line
    // background for a moment.
    insSamePara = FALSE;
    if (insLen > 0)
        insSamePara = (EditorGetParagraphNumber(hEdit, caret - insLen) ==
                       EditorGetParagraphNumber(hEdit, caret));

    insInside = wantLine && lineSame && NbDoc(pDoc)->pHighlightRange != NULL &&
                insSamePara &&
                (caret - insLen) >= start && caret <= end;

    prevSelLen = NbDoc(pDoc)->fgPrevSelLen;
    prevTextLen = NbDoc(pDoc)->fgPrevTextLen;
    NbDoc(pDoc)->fgPrevTextLen = textLen;
    NbDoc(pDoc)->fgPrevSelLen = wantSel ? (selEnd - selStart) : 0;

    needInsFix = insLen > 0;
    (void)prevSelLen;

    codeDirty = g_settings.codeHighlighting && NbDoc(pDoc)->bCodeHighlightParaDirty;

    // codeDirty: there was a text edit (EN_CHANGE) and code highlighting must be
    // recalculated. Without this, deleting a character (Backspace/Delete) with the
    // line and selection unchanged returned before the Highlighting block, and the
    // word left of a deleted trigger kept its highlight.
    if (lineSame && selSame && !needInsFix && !codeDirty)
    {
        s_bUpdatingHighlight = FALSE;
        return;
    }

    if (!needInsFix && !codeDirty && prevTextLen >= 0 && prevTextLen == textLen)
    {
        EditorMoveActiveColors(hEdit, pDoc,
                               wantLine ? start : 0, wantLine ? end : 0,
                               wantSel ? selStart : 0, wantSel ? selEnd : 0);
        s_bUpdatingHighlight = FALSE;
        return;
    }

    pTextDoc = EditorGetTextDocument(hEdit);
    oldMask = (DWORD)SendMessageW(hEdit, EM_SETEVENTMASK, 0, 0);
    modified = (BOOL)SendMessageW(hEdit, EM_GETMODIFY, 0, 0);

    if (pTextDoc != NULL)
        pTextDoc->Undo(tomSuspend, NULL);

    if (!selSame && NbDoc(pDoc)->pSelectionRange != NULL)
    {
        long rs = 0;
        long re = 0;

        NbDoc(pDoc)->pSelectionRange->GetStart(&rs);
        NbDoc(pDoc)->pSelectionRange->GetEnd(&re);
        EditorPaintSelectionRange(NbDoc(pDoc)->pSelectionRange, FALSE);
        EditorRecolorHighlightSpan(pTextDoc, rs, re);
        NbDoc(pDoc)->pSelectionRange->Release();
        NbDoc(pDoc)->pSelectionRange = NULL;
        grayedSel = TRUE;
    }

    if (!lineSame && NbDoc(pDoc)->pHighlightRange != NULL)
    {
        long rs = 0;
        long re = 0;

        NbDoc(pDoc)->pHighlightRange->GetStart(&rs);
        NbDoc(pDoc)->pHighlightRange->GetEnd(&re);
        EditorPaintLineRange(NbDoc(pDoc)->pHighlightRange, FALSE);
        EditorRecolorHighlightSpan(pTextDoc, rs, re);
        NbDoc(pDoc)->pHighlightRange->Release();
        NbDoc(pDoc)->pHighlightRange = NULL;
        grayedLine = TRUE;
    }

    if (needInsFix && pTextDoc != NULL)
    {
        if (SUCCEEDED(pTextDoc->Range(caret - insLen, caret, &pRange)) && pRange != NULL)
        {
            EditorPaintLineRange(pRange, insInside);
            pRange->Release();
            pRange = NULL;
        }
    }

    if (lineSame && (grayedSel || needInsFix))
        EditorPaintLineRange(NbDoc(pDoc)->pHighlightRange, TRUE);
    if (selSame && (grayedLine || needInsFix))
        EditorPaintSelectionRange(NbDoc(pDoc)->pSelectionRange, TRUE);

    if (!lineSame && wantLine && pTextDoc != NULL && end > start)
    {
        if (SUCCEEDED(pTextDoc->Range(start, end, &pRange)) && pRange != NULL)
        {
            EditorPaintLineRange(pRange, TRUE);
            NbDoc(pDoc)->pHighlightRange = pRange;
            pRange = NULL;
        }
    }

    // ===================================================================
    // MINIMALIST UNIVERSAL HIGHLIGHTING (CURRENT LINE)
    // ===================================================================
    if (g_settings.codeHighlighting && pTextDoc != NULL && end > start)
    {
        int hlStart = start;
        BOOL samePara;

        // When editing, the previous paragraph may also have changed (Enter splits
        // the line; deleting an Enter joins two). Reapplies both. Using the previous
        // character avoids depending on the TOM 0/1-based numbering.
        if (codeDirty && start > 0)
        {
            int prevStart = EditorGetParagraphStart(hEdit, start - 1);
            if (prevStart >= 0 && prevStart < hlStart)
                hlStart = prevStart;
        }

        samePara = NbDoc(pDoc)->bCodeHighlightParaValid &&
                   NbDoc(pDoc)->codeHighlightParaStart == hlStart &&
                   NbDoc(pDoc)->codeHighlightParaEnd == end;

        if (codeDirty || !samePara)
        {
            // Clears the previous styles of the block (bold/italic/underline/
            // strike and color) to recalculate
            ITextRange* pCleanRange = NULL;
            if (SUCCEEDED(pTextDoc->Range(hlStart, end, &pCleanRange)) && pCleanRange != NULL)
            {
                ITextFont* pFont = NULL;
                if (SUCCEEDED(pCleanRange->GetFont(&pFont)) && pFont != NULL)
                {
                    pFont->SetBold(tomFalse);
                    pFont->SetItalic(tomFalse);
                    pFont->SetUnderline(tomNone);
                    pFont->SetStrikeThrough(tomFalse);
                    pFont->SetForeColor(NOTBAD_TEXT_COLOR);
                    pFont->Release();
                }
                pCleanRange->Release();
            }

            // Applies the intelligent Highlighting to the span
            EditorApplyUniversalHighlight(pTextDoc, hlStart, end);

            // The cleanup above also returned the current line to gray: reassert its
            // black (the highlighted background uses NOTBAD_ACTIVE_TEXT_COLOR).
            if (wantLine && NbDoc(pDoc)->pHighlightRange != NULL)
                EditorPaintLineRange(NbDoc(pDoc)->pHighlightRange, TRUE);

            NbDoc(pDoc)->codeHighlightParaStart = hlStart;
            NbDoc(pDoc)->codeHighlightParaEnd = end;
            NbDoc(pDoc)->bCodeHighlightParaValid = TRUE;
            NbDoc(pDoc)->bCodeHighlightParaDirty = FALSE;
        }
    }
    // ===================================================================

    if (!selSame && wantSel && pTextDoc != NULL)
    {
        if (SUCCEEDED(pTextDoc->Range(selStart, selEnd, &pRange)) && pRange != NULL)
        {
            EditorPaintSelectionRange(pRange, TRUE);
            NbDoc(pDoc)->pSelectionRange = pRange;
            pRange = NULL;
        }
    }

    if (!wantSel && (needInsFix || !selSame) && pTextDoc != NULL)
    {
        ITextSelection* pSel = NULL;

        if (SUCCEEDED(pTextDoc->GetSelection(&pSel)) && pSel != NULL)
        {
            // At the end of the text RichEdit formats the virtual paragraph mark.
            // Giving it a background (with SES_EXTENDBACKCOLOR) painted the whole
            // viewport when resizing the window; there only the text color changes.
            if (wantLine && caret >= textLen)
                EditorPaintSelectionRange(pSel, TRUE);
            else
                EditorPaintLineRange(pSel, wantLine);
            pSel->Release();
        }
    }

    if (pTextDoc != NULL)
    {
        pTextDoc->Undo(tomResume, NULL);
        pTextDoc->Release();
    }

    SendMessageW(hEdit, EM_SETMODIFY, modified, 0);
    SendMessageW(hEdit, EM_SETEVENTMASK, 0, oldMask);
    s_bUpdatingHighlight = FALSE;
}


void EditorApplyCurrentLineHighlight(void)
{
    size_t i;

    for (i = 0; i < g_documents.size(); ++i)
        EditorUpdateCurrentLineHighlight(g_documents[i]->hEdit);
}

// ===========================================================================
// Indentation.
// ===========================================================================
static void GetLineIndent(HWND hEdit, int line, LPWSTR lpBuffer, int cchBuffer)
{
    TEXTRANGEW range = {};
    int start;
    int length;
    int count;

    lpBuffer[0] = L'\0';
    if (cchBuffer <= 0)
        return;

    start = (int)SendMessageW(hEdit, EM_LINEINDEX, line, 0);
    if (start < 0)
        return;

    length = (int)SendMessageW(hEdit, EM_LINELENGTH, start, 0);
    if (length <= 0)
        return;

    if (length > cchBuffer - 1)
        length = cchBuffer - 1;

    range.chrg.cpMin = start;
    range.chrg.cpMax = start + length;
    range.lpstrText = lpBuffer;
    SendMessageW(hEdit, EM_GETTEXTRANGE, 0, (LPARAM)&range);
    lpBuffer[length] = L'\0';

    count = 0;
    while (count < length && (lpBuffer[count] == L' ' || lpBuffer[count] == L'\t'))
        ++count;
    lpBuffer[count] = L'\0';
}

// Visual columns of a sequence of spaces/tabs, expanding each tab to the next
// multiple of the configured width.
static int GetIndentColumns(const WCHAR* lpText, int cchText, int tabWidth)
{
    int column = 0;
    int i;

    for (i = 0; i < cchText; ++i)
    {
        if (lpText[i] == L'\t')
            column += tabWidth - (column % tabWidth);
        else
            column += 1;
    }

    return column;
}

// Builds the indentation in the chosen style (spaces by default or tabs).
static int BuildIndentString(int columns, int tabWidth, BOOL useTabs,
                             LPWSTR lpBuffer, int cchBuffer)
{
    int length = 0;

    if (cchBuffer <= 0)
        return 0;

    if (useTabs)
    {
        while (columns >= tabWidth && length < cchBuffer - 1)
        {
            lpBuffer[length++] = L'\t';
            columns -= tabWidth;
        }
    }

    while (columns > 0 && length < cchBuffer - 1)
    {
        lpBuffer[length++] = L' ';
        --columns;
    }

    lpBuffer[length] = L'\0';
    return length;
}

// Reapplies to the active editor all indentation settings loaded from the
// registry (tab width and spaces/tabs style). Called at startup and after the
// indentation dialog.
void EditorApplyIndentation(void)
{
    size_t i;

    EditorApplyTabWidth();

    for (i = 0; i < g_documents.size(); ++i)
        NbDoc(g_documents[i])->bIndentBlockValid = FALSE;

    EditorUpdateCurrentLineHighlight(g_hWndEdit);
    InvalidateLineNumbers();
    UpdateStatusBar();
}

static int EditorIndentColumnsAt(HWND hEdit, int start, int textLen, BOOL* pbBlank)
{
    TEXTRANGEW tr = {};
    WCHAR szBuf[1024];
    int tabWidth = g_settings.tabWidth > 0 ? g_settings.tabWidth : 4;
    int got;
    int col = 0;
    int i;

    if (pbBlank != NULL)
        *pbBlank = TRUE;

    if (hEdit == NULL || start < 0 || start >= textLen)
        return 0;

    tr.chrg.cpMin = start;
    tr.chrg.cpMax = start + (LONG)(ARRAYSIZE(szBuf) - 1);
    if (tr.chrg.cpMax > textLen)
        tr.chrg.cpMax = textLen;
    tr.lpstrText = szBuf;

    got = (int)SendMessageW(hEdit, EM_GETTEXTRANGE, 0, (LPARAM)&tr);
    if (got <= 0)
        return 0;

    for (i = 0; i < got; ++i)
    {
        WCHAR ch = szBuf[i];

        if (ch == L' ')
            ++col;
        else if (ch == L'\t')
            col = (col / tabWidth + 1) * tabWidth;
        else
            break;
    }

    if (pbBlank != NULL)
        *pbBlank = (i >= got) || (szBuf[i] == L'\r' || szBuf[i] == L'\n');

    return col;
}

void EditorUpdateIndentBlock(HWND hEdit, int caret, int textLen)
{
    Document* pDoc;
    IRichEditOle* pOle = NULL;
    ITextDocument* pTextDoc = NULL;
    ITextRange* pIter = NULL;
    ITextRange* pProbe = NULL;
    long para = 0;
    long anchorPara;
    long firstPara;
    long lastPara;
    long paraCount;
    long start = 0;
    long anchorStart = 0;
    long lineStart = 0;
    long moved = 0;
    int base;
    int indent;
    int guard;
    int kind = 0;
    BOOL blank = FALSE;
    BOOL caretBlank;
    BOOL found = FALSE;
    BOOL foundForward = FALSE;
    BOOL isHeader = FALSE;
    BOOL isCloser = FALSE;
    BOOL noBlock = FALSE;

    pDoc = DocFromEdit(hEdit);
    if (pDoc == NULL || hEdit == NULL || textLen < 0 || !g_settings.autoIndent)
        return;

    if (SendMessageW(hEdit, EM_GETOLEINTERFACE, 0, (LPARAM)&pOle) == 0 || pOle == NULL)
        return;
    if (FAILED(pOle->QueryInterface(__uuidof(ITextDocument), (void**)&pTextDoc)) ||
        pTextDoc == NULL)
    {
        pOle->Release();
        return;
    }
    pOle->Release();

    if (FAILED(pTextDoc->Range(caret, caret, &pIter)) || pIter == NULL)
    {
        pTextDoc->Release();
        return;
    }

    pIter->GetIndex(tomParagraph, &para);
    pIter->StartOf(tomParagraph, 0, &moved);
    pIter->GetStart(&start);

    base = EditorIndentColumnsAt(hEdit, (int)start, textLen, &blank);
    caretBlank = blank;
    anchorPara = para;
    anchorStart = start;

    if (blank && base == 0)
    {
        if (SUCCEEDED(pTextDoc->Range(start, start, &pProbe)) && pProbe != NULL)
        {
            guard = 0;
            while (guard++ < 256)
            {
                moved = 0;
                if (FAILED(pProbe->Move(tomParagraph, -1, &moved)) || moved == 0)
                    break;
                pProbe->GetStart(&lineStart);
                indent = EditorIndentColumnsAt(hEdit, (int)lineStart, textLen, &blank);
                if (!blank)
                {
                    pProbe->GetIndex(tomParagraph, &anchorPara);
                    anchorStart = lineStart;
                    base = indent;
                    found = TRUE;
                    break;
                }
            }
            pProbe->Release();
            pProbe = NULL;
        }

        if (!found)
        {
            if (SUCCEEDED(pTextDoc->Range(start, start, &pProbe)) && pProbe != NULL)
            {
                guard = 0;
                while (guard++ < 256)
                {
                    moved = 0;
                    if (FAILED(pProbe->Move(tomParagraph, 1, &moved)) || moved == 0)
                        break;
                    pProbe->GetStart(&lineStart);
                    indent = EditorIndentColumnsAt(hEdit, (int)lineStart, textLen, &blank);
                    if (!blank)
                    {
                        pProbe->GetIndex(tomParagraph, &anchorPara);
                        anchorStart = lineStart;
                        base = indent;
                        found = TRUE;
                        foundForward = TRUE;
                        break;
                    }
                }
                pProbe->Release();
                pProbe = NULL;
            }
        }

        if (!found)
            base = 0;
    }

    paraCount = EditorGetParagraphCount(hEdit);

    pIter->SetRange(anchorStart, anchorStart);
    guard = 0;
    while (guard++ < 4096)
    {
        moved = 0;
        if (FAILED(pIter->Move(tomParagraph, 1, &moved)) || moved == 0)
            break;
        pIter->GetStart(&lineStart);
        indent = EditorIndentColumnsAt(hEdit, (int)lineStart, textLen, &blank);
        if (blank)
            continue;
        isHeader = (indent > base);
        break;
    }

    if (!isHeader)
    {
        pIter->SetRange(anchorStart, anchorStart);
        guard = 0;
        while (guard++ < 4096)
        {
            moved = 0;
            if (FAILED(pIter->Move(tomParagraph, -1, &moved)) || moved == 0)
                break;
            pIter->GetStart(&lineStart);
            indent = EditorIndentColumnsAt(hEdit, (int)lineStart, textLen, &blank);
            if (blank)
                continue;
            isCloser = (indent > base);
            break;
        }
    }

    if (isHeader)
        kind = 1;
    else if (isCloser)
        kind = 2;

    // Empty line (no indentation) that inherited the anchor from a neighboring
    // line:
    // - previous anchor that closes a block (kind 2): the empty line comes after
    //   the block, so it does not belong to it;
    // - next anchor that opens a block (kind 1): the empty line comes before
    //   the block start, so it also does not belong to it.
    // In these cases the empty line itself becomes the anchor, at the same level
    // as the neighbor. At level 0 no block is highlighted; at level > 0 the parent
    // block applies. An empty line right after the block header (kind 1 with a
    // previous anchor) stays inside it.
    if (caretBlank && found && (kind == 2 || (kind == 1 && foundForward)))
    {
        anchorPara = para;
        anchorStart = start;
        kind = 0;
    }

    if (NbDoc(pDoc)->bIndentBlockValid &&
        NbDoc(pDoc)->indentBlockParaCount == (int)paraCount &&
        NbDoc(pDoc)->indentBlockBase == base &&
        NbDoc(pDoc)->indentBlockKind == kind &&
        (NbDoc(pDoc)->indentBlockFirst == 0 ||
         (para >= NbDoc(pDoc)->indentBlockFirst && para <= NbDoc(pDoc)->indentBlockLast)) &&
        (kind == 0 || NbDoc(pDoc)->indentBlockAnchorPara == (int)anchorPara))
    {
        pIter->Release();
        pTextDoc->Release();
        return;
    }

    // Block computed as before (indentation only). The only difference is the
    // trim of the two boundary lines: neither the line immediately above nor the
    // one immediately below the indented block is included.
    firstPara = anchorPara;
    lastPara = anchorPara;

    if (kind == 1)
    {
        lastPara = paraCount;

        pIter->SetRange(anchorStart, anchorStart);
        guard = 0;
        while (guard++ < 4096)
        {
            moved = 0;
            if (FAILED(pIter->Move(tomParagraph, 1, &moved)) || moved == 0)
                break;
            pIter->GetStart(&lineStart);
            indent = EditorIndentColumnsAt(hEdit, (int)lineStart, textLen, &blank);
            if (blank)
                continue;
            if (indent <= base)
            {
                pIter->GetIndex(tomParagraph, &lastPara);
                lastPara -= 1;                 // trim: drops the line below
                break;
            }
        }

        firstPara = anchorPara + 1;            // trim: drops the line above
    }
    else if (kind == 2)
    {
        firstPara = 1;
        lastPara = anchorPara - 1;             // trim: drops the line below

        pIter->SetRange(anchorStart, anchorStart);
        guard = 0;
        while (guard++ < 4096)
        {
            moved = 0;
            if (FAILED(pIter->Move(tomParagraph, -1, &moved)) || moved == 0)
                break;
            pIter->GetStart(&lineStart);
            indent = EditorIndentColumnsAt(hEdit, (int)lineStart, textLen, &blank);
            pIter->GetIndex(tomParagraph, &firstPara);
            if (!blank && indent <= base)
            {
                firstPara += 1;                // trim: drops the line above
                break;
            }
        }
    }
    else if (base == 0)
    {
        noBlock = TRUE;
    }
    else
    {
        pIter->SetRange(anchorStart, anchorStart);
        guard = 0;
        while (guard++ < 4096)
        {
            moved = 0;
            if (FAILED(pIter->Move(tomParagraph, -1, &moved)) || moved == 0)
                break;
            pIter->GetStart(&lineStart);
            indent = EditorIndentColumnsAt(hEdit, (int)lineStart, textLen, &blank);
            pIter->GetIndex(tomParagraph, &firstPara);
            if (!blank && indent < base)
            {
                firstPara += 1;                // trim: drops the line above
                break;
            }
        }

        pIter->SetRange(anchorStart, anchorStart);
        guard = 0;
        while (guard++ < 4096)
        {
            moved = 0;
            if (FAILED(pIter->Move(tomParagraph, 1, &moved)) || moved == 0)
                break;
            pIter->GetStart(&lineStart);
            indent = EditorIndentColumnsAt(hEdit, (int)lineStart, textLen, &blank);
            pIter->GetIndex(tomParagraph, &lastPara);
            if (!blank && indent < base)
            {
                lastPara -= 1;                 // trim: drops the line below
                break;
            }
        }
    }

    if (noBlock)
    {
        firstPara = 0;
        lastPara = 0;
    }
    else
    {
        if (caretBlank)
        {
            if (para < firstPara)
                firstPara = para;
            if (para > lastPara)
                lastPara = para;
        }

        // The trim may empty the block (opener followed by closer).
        if (lastPara < firstPara)
        {
            firstPara = 0;
            lastPara = 0;
        }
        else
        {
            if (firstPara < 1)
                firstPara = 1;
            if (lastPara > paraCount)
                lastPara = paraCount;
        }
    }

    if (!NbDoc(pDoc)->bIndentBlockValid ||
        NbDoc(pDoc)->indentBlockFirst != (int)firstPara ||
        NbDoc(pDoc)->indentBlockLast != (int)lastPara)
    {
        NbDoc(pDoc)->indentBlockFirst = (int)firstPara;
        NbDoc(pDoc)->indentBlockLast = (int)lastPara;
        if (pDoc == g_pActiveDoc)
            InvalidateLineNumbers();
    }

    NbDoc(pDoc)->indentBlockBase = base;
    NbDoc(pDoc)->indentBlockParaCount = (int)paraCount;
    NbDoc(pDoc)->indentBlockKind = kind;
    NbDoc(pDoc)->indentBlockAnchorPara = (kind == 0) ? 0 : (int)anchorPara;
    NbDoc(pDoc)->bIndentBlockValid = TRUE;

    pIter->Release();
    pTextDoc->Release();
}

// TranslateMessage has already queued the key's WM_CHAR before the WM_KEYDOWN
// arrives here; if it is not removed, RichEdit acts on it after us.
static void RemovePendingChar(HWND hEdit, WCHAR ch)
{
    MSG chMsg;

    if (PeekMessageW(&chMsg, hEdit, WM_CHAR, WM_CHAR, PM_NOREMOVE) &&
        chMsg.wParam == (WPARAM)ch)
    {
        PeekMessageW(&chMsg, hEdit, WM_CHAR, WM_CHAR, PM_REMOVE);
    }
}

// RichEdit 5.0 handles Enter already on WM_KEYDOWN (inserts the line break by
// itself), so auto-indent must act here and not on WM_CHAR.
static BOOL EditorHandleEnter(HWND hEdit)
{
    WCHAR szIndent[256];
    WCHAR szInsert[1024];
    int start;
    int end;
    int line;
    int caret;
    int columns;
    int indentLength;

    if (!g_settings.autoIndent)
        return FALSE;

    // Shift/Ctrl/Alt+Enter keeps RichEdit's default behavior.
    if ((GetKeyState(VK_SHIFT) | GetKeyState(VK_CONTROL) | GetKeyState(VK_MENU)) & 0x8000)
        return FALSE;

    GetEditSelection(hEdit, &start, &end);

    // With a marked area, Enter behaves as if auto-indent were off: RichEdit
    // replaces the selection with a single line break and the caret is not placed
    // in indentation.
    if (start != end)
        return FALSE;

    // Caret at the absolute start of the paragraph (column 0): Enter just pushes
    // the line down, without looking for indentation, and the caret stays at the
    // start of the next line. This applies to the logical paragraph, not the
    // Word Wrap visual line.
    if (start == EditorGetParagraphStart(hEdit, start))
        return FALSE;

    line = (int)SendMessageW(hEdit, EM_LINEFROMCHAR, start, 0);
    if (line < 0)
        line = 0;
    GetLineIndent(hEdit, line, szIndent, ARRAYSIZE(szIndent));

    // Reapplies the indentation in the configured style, so a new line does not
    // mix tabs and spaces with the rest of the file.
    columns = GetIndentColumns(szIndent, lstrlenW(szIndent), GetTabWidth());
    indentLength = BuildIndentString(columns, GetTabWidth(),
                                     g_settings.indentWithTabs,
                                     szIndent, ARRAYSIZE(szIndent));

    StringCchPrintfW(szInsert, ARRAYSIZE(szInsert), L"\r%s", szIndent);
    caret = start + 1 + indentLength;

    RemovePendingChar(hEdit, L'\r');

    SendMessageW(hEdit, EM_REPLACESEL, TRUE, (LPARAM)szInsert);
    SendMessageW(hEdit, EM_SETSEL, caret, caret);
    InvalidateLineNumbers();
    UpdateStatusBar();
    return TRUE;
}

// Home with auto-indent active: first goes to the start of the line text (after
// the indentation); once there, the default Home goes to the real start.
static BOOL EditorHandleHome(HWND hEdit)
{
    WCHAR szLine[2048];
    int start;
    int end;
    int line;
    int lineStart;
    int lineLen;
    int indent;
    int target;

    if (!g_settings.autoIndent)
        return FALSE;

    if ((GetKeyState(VK_CONTROL) | GetKeyState(VK_MENU)) & 0x8000)
        return FALSE;

    GetEditSelection(hEdit, &start, &end);
    if (start != end)
        return FALSE;

    line = (int)SendMessageW(hEdit, EM_LINEFROMCHAR, start, 0);
    if (line < 0)
        return FALSE;

    lineStart = (int)SendMessageW(hEdit, EM_LINEINDEX, line, 0);
    if (lineStart < 0)
        return FALSE;

    lineLen = (int)SendMessageW(hEdit, EM_LINELENGTH, lineStart, 0);
    if (lineLen <= 0)
        return FALSE;
    if (lineLen > (int)ARRAYSIZE(szLine) - 1)
        lineLen = (int)ARRAYSIZE(szLine) - 1;

    *(WORD*)szLine = (WORD)lineLen;
    lineLen = (int)SendMessageW(hEdit, EM_GETLINE, line, (LPARAM)szLine);
    if (lineLen <= 0)
        return FALSE;

    for (indent = 0; indent < lineLen; ++indent)
    {
        if (szLine[indent] != L' ' && szLine[indent] != L'\t')
            break;
    }

    target = lineStart + indent;
    if (start == target || (start == lineStart && indent == 0))
        return FALSE;

    // With Shift (no previous selection) extends the selection to the target.
    if (GetKeyState(VK_SHIFT) & 0x8000)
        SendMessageW(hEdit, EM_SETSEL, start, target);
    else
        SendMessageW(hEdit, EM_SETSEL, target, target);

    SendMessageW(hEdit, EM_SCROLLCARET, 0, 0);
    UpdateStatusBar();
    return TRUE;
}

// Replaces a span without painting the intermediate selection. Without this, the
// indentation Delete/Backspace flickers marking the characters before deleting.
static void EditorReplaceSilently(HWND hEdit, int start, int end, LPCWSTR lpText)
{
    CHARRANGE cr = { start, end };

    SendMessageW(hEdit, WM_SETREDRAW, FALSE, 0);
    SendMessageW(hEdit, EM_EXSETSEL, 0, (LPARAM)&cr);
    SendMessageW(hEdit, EM_REPLACESEL, TRUE, (LPARAM)lpText);
    SendMessageW(hEdit, WM_SETREDRAW, TRUE, 0);
    RedrawWindow(hEdit, NULL, NULL, RDW_INVALIDATE | RDW_FRAME);
}

// RichEdit internal text (line breaks with CR only), aligned to the indices of
// EM_EXGETSEL/EM_EXSETSEL. The caller frees it with LocalFree.
static LPWSTR EditorGetText(HWND hEdit, int* pcch)
{
    GETTEXTLENGTHEX gtl = {};
    GETTEXTEX gt = {};
    LPWSTR lpText;
    int length;
    int copied;

    *pcch = 0;

    gtl.flags = GTL_DEFAULT | GTL_NUMCHARS;
    gtl.codepage = 1200;    // CP_UTF16
    length = (int)SendMessageW(hEdit, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
    if (length < 0)
        length = 0;

    lpText = (LPWSTR)LocalAlloc(LMEM_ZEROINIT, ((SIZE_T)length + 1) * sizeof(WCHAR));
    if (lpText == NULL)
        return NULL;

    gt.cb = (DWORD)(((SIZE_T)length + 1) * sizeof(WCHAR));
    gt.flags = GT_DEFAULT;
    gt.codepage = 1200;
    copied = (int)SendMessageW(hEdit, EM_GETTEXTEX, (WPARAM)&gt, (LPARAM)lpText);
    if (copied < 0 || copied > length)
        copied = length;
    lpText[copied] = L'\0';

    *pcch = copied;
    return lpText;
}

// Tab / Shift+Tab on a block. The lines are logical paragraphs (not the visual
// Word Wrap lines) and the whole block is replaced in a single substitution: one
// undo step and no flicker.
static BOOL EditorIndentBlock(HWND hEdit, BOOL shift)
{
    LPWSTR lpText;
    int cchText;
    int start;
    int end;
    int effEnd;
    int rangeStart;
    int rangeEnd;
    int tabWidth = GetTabWidth();
    WCHAR szUnit[64];
    int unitLength;
    std::vector<int> lineStarts;
    std::vector<int> removes;
    std::wstring block;
    int pos;
    int newStart;
    int newEnd;
    DWORD oldMask;
    size_t i;

    unitLength = BuildIndentString(tabWidth, tabWidth, g_settings.indentWithTabs,
                                   szUnit, ARRAYSIZE(szUnit));

    lpText = EditorGetText(hEdit, &cchText);
    if (lpText == NULL)
        return TRUE;

    GetEditSelection(hEdit, &start, &end);
    if (start < 0)
        start = 0;
    if (end > cchText)
        end = cchText;
    if (start > end)
        start = end;

    // A selection that ends at the start of a line does not include that line.
    effEnd = end;
    if (end > start && end > 0 && lpText[end - 1] == L'\r')
        --effEnd;

    rangeStart = start;
    while (rangeStart > 0 && lpText[rangeStart - 1] != L'\r')
        --rangeStart;

    rangeEnd = effEnd;
    while (rangeEnd < cchText && lpText[rangeEnd] != L'\r')
        ++rangeEnd;

    pos = rangeStart;
    for (;;)
    {
        int lineEnd = pos;
        int remove = 0;

        while (lineEnd < rangeEnd && lpText[lineEnd] != L'\r')
            ++lineEnd;

        lineStarts.push_back(pos);

        if (!shift)
        {
            block.append(szUnit, (size_t)unitLength);
        }
        else
        {
            if (pos < lineEnd && lpText[pos] == L'\t')
            {
                remove = 1;
            }
            else
            {
                while (remove < tabWidth && pos + remove < lineEnd &&
                       lpText[pos + remove] == L' ')
                    ++remove;
            }
        }

        removes.push_back(remove);
        block.append(lpText + pos + remove, (size_t)(lineEnd - pos - remove));

        if (lineEnd >= rangeEnd)
            break;

        block.push_back(L'\r');
        pos = lineEnd + 1;
    }

    // Resulting selection.
    if (!shift)
    {
        newStart = start + unitLength;
        newEnd = end + unitLength * (int)lineStarts.size();
    }
    else
    {
        // Each end only backs up by what was removed BEFORE it (never past the
        // start of its own line), otherwise the selection leaks to the line above.
        newStart = start;
        newEnd = end;
        for (i = 0; i < lineStarts.size(); ++i)
        {
            int before = start - lineStarts[i];

            if (before < 0)
                before = 0;
            if (before > removes[i])
                before = removes[i];
            newStart -= before;

            before = end - lineStarts[i];
            if (before < 0)
                before = 0;
            if (before > removes[i])
                before = removes[i];
            newEnd -= before;
        }

        if (newStart < 0)
            newStart = 0;
        if (newEnd < newStart)
            newEnd = newStart;
    }

    LocalFree(lpText);

    {
        BOOL changed = FALSE;

        for (i = 0; i < removes.size(); ++i)
        {
            if (!shift || removes[i] > 0)
            {
                changed = TRUE;
                break;
            }
        }

        // Shift+Tab with nothing to remove: just preserve the selection.
        if (!changed)
            return TRUE;
    }

    oldMask = EditorBeginBatch(hEdit);

    SendMessageW(hEdit, EM_SETSEL, rangeStart, rangeEnd);
    SendMessageW(hEdit, EM_REPLACESEL, TRUE, (LPARAM)block.c_str());
    SendMessageW(hEdit, EM_SETSEL, newStart, newEnd);

    EditorEndBatch(hEdit, oldMask);

    // The batch substitution does not generate EN_CHANGE, so the highlight must
    // be redone here; without this the whole block loses bold/italic.
    {
        Document* pDoc = DocFromEdit(hEdit);

        if (pDoc != NULL)
        {
            EditorRestartUniversalHighlight(pDoc, FALSE);
            EditorUpdateCurrentLineHighlight(hEdit);
            EditorProcessViewportHighlight();
        }
    }

    if (DocFromEdit(hEdit) != NULL)
        DocUpdateTabTitle(DocFromEdit(hEdit));
    UpdateWindowTitle();
    InvalidateLineNumbers();
    UpdateStatusBar();
    UpdateEditMenuState(g_hWndMain);
    return TRUE;
}

// Backspace with auto-indent active: inside the indentation (only spaces/tabs
// between the line start and the caret) moves back one whole level: one Tab, or
// the spaces up to the previous multiple of the tab width. Otherwise, normal
// Backspace.
static BOOL EditorHandleBackspace(HWND hEdit)
{
    WCHAR szBefore[512] = {};
    TEXTRANGEW range = {};
    int start;
    int end;
    int paraStart;
    int count;
    int tabWidth;
    int remove;

    if (!g_settings.autoIndent)
        return FALSE;

    if ((GetKeyState(VK_CONTROL) | GetKeyState(VK_MENU)) & 0x8000)
        return FALSE;

    if (GetWindowLongPtrW(hEdit, GWL_STYLE) & ES_READONLY)
        return FALSE;

    GetEditSelection(hEdit, &start, &end);
    if (start != end || start <= 0)
        return FALSE;

    paraStart = EditorGetParagraphStart(hEdit, start);
    count = start - paraStart;
    if (count <= 0 || count >= (int)ARRAYSIZE(szBefore))
        return FALSE;

    range.chrg.cpMin = paraStart;
    range.chrg.cpMax = start;
    range.lpstrText = szBefore;
    if ((int)SendMessageW(hEdit, EM_GETTEXTRANGE, 0, (LPARAM)&range) != count)
        return FALSE;

    for (int i = 0; i < count; ++i)
    {
        if (szBefore[i] != L' ' && szBefore[i] != L'\t')
            return FALSE;
    }

    if (szBefore[count - 1] == L'\t')
    {
        remove = 1;
    }
    else
    {
        int spaces = 0;

        while (spaces < count && szBefore[count - 1 - spaces] == L' ')
            ++spaces;

        tabWidth = GetTabWidth();
        remove = spaces % tabWidth;
        if (remove == 0)
            remove = tabWidth;
        if (remove > spaces)
            remove = spaces;
    }

    // The WM_CHAR(Backspace) was already queued by TranslateMessage.
    RemovePendingChar(hEdit, L'\b');

    EditorReplaceSilently(hEdit, start - remove, start, L"");
    InvalidateLineNumbers();
    UpdateStatusBar();
    return TRUE;
}

// Tab with no selection: inserts the indentation in the configured style (spaces
// by default), advancing to the next visual tab stop.
static BOOL EditorHandleTabAtCaret(HWND hEdit)
{
    WCHAR szBefore[4096];
    WCHAR szSpaces[64];
    TEXTRANGEW range = {};
    int start;
    int end;
    int paraStart;
    int length;
    int spaces;

    if (GetWindowLongPtrW(hEdit, GWL_STYLE) & ES_READONLY)
        return FALSE;

    RemovePendingChar(hEdit, L'\t');

    if (g_settings.indentWithTabs)
    {
        SendMessageW(hEdit, EM_REPLACESEL, TRUE, (LPARAM)L"\t");
        InvalidateLineNumbers();
        UpdateStatusBar();
        return TRUE;
    }

    GetEditSelection(hEdit, &start, &end);
    paraStart = EditorGetParagraphStart(hEdit, start);
    length = start - paraStart;
    if (length <= 0)
    {
        spaces = GetTabWidth();
    }
    else
    {
        if (length > (int)ARRAYSIZE(szBefore) - 1)
            length = (int)ARRAYSIZE(szBefore) - 1;

        range.chrg.cpMin = paraStart;
        range.chrg.cpMax = paraStart + length;
        range.lpstrText = szBefore;
        SendMessageW(hEdit, EM_GETTEXTRANGE, 0, (LPARAM)&range);
        szBefore[length] = L'\0';

        spaces = GetTabWidth() - (GetIndentColumns(szBefore, length, GetTabWidth()) %
                                 GetTabWidth());
    }

    if (spaces < 1)
        spaces = GetTabWidth();
    if (spaces > (int)ARRAYSIZE(szSpaces) - 1)
        spaces = (int)ARRAYSIZE(szSpaces) - 1;

    for (int i = 0; i < spaces; ++i)
        szSpaces[i] = L' ';
    szSpaces[spaces] = L'\0';

    SendMessageW(hEdit, EM_REPLACESEL, TRUE, (LPARAM)szSpaces);
    InvalidateLineNumbers();
    UpdateStatusBar();
    return TRUE;
}

// Forward Delete inside indentation made with spaces: consumes the spaces up to
// the next level, as Delete does with a tab. Only valid when auto-indent is on
// and the configured style is spaces.
static int GetForwardIndentDeleteCount(HWND hEdit, int start)
{
    WCHAR szPrefix[512];
    TEXTRANGEW range = {};
    int paraStart;
    int column;
    int remove;
    int spaces;
    int tabWidth = GetTabWidth();

    if (!g_settings.autoIndent || g_settings.indentWithTabs)
        return 0;

    paraStart = EditorGetParagraphStart(hEdit, start);
    column = start - paraStart;
    if (column < 0 || column >= (int)ARRAYSIZE(szPrefix))
        return 0;

    if (column > 0)
    {
        int i;

        range.chrg.cpMin = paraStart;
        range.chrg.cpMax = start;
        range.lpstrText = szPrefix;
        if ((int)SendMessageW(hEdit, EM_GETTEXTRANGE, 0, (LPARAM)&range) != column)
            return 0;

        for (i = 0; i < column; ++i)
        {
            if (szPrefix[i] != L' ')
                return 0;
        }
    }

    remove = tabWidth - (column % tabWidth);
    if (remove <= 0)
        remove = tabWidth;

    spaces = 0;
    while (spaces < remove && GetEditCharAt(hEdit, start + spaces) == L' ')
        ++spaces;

    return spaces;
}

// Explicit Delete: RichEdit stops deleting the character to the right when the
// key is consumed by other paths. Here the action is guaranteed for both a
// selection and the character under the caret.
static BOOL EditorHandleDelete(HWND hEdit)
{
    int start;
    int end;
    int length;
    int deleteEnd;
    int indentDelete;
    WCHAR ch;

    if (GetWindowLongPtrW(hEdit, GWL_STYLE) & ES_READONLY)
        return FALSE;

    GetEditSelection(hEdit, &start, &end);
    if (start < 0)
        start = 0;

    if (start == end)
    {
        indentDelete = GetForwardIndentDeleteCount(hEdit, start);
        if (indentDelete > 0)
        {
            deleteEnd = start + indentDelete;
        }
        else
        {
            GETTEXTLENGTHEX gtl = {};
            gtl.flags = GTL_DEFAULT | GTL_NUMCHARS;
            gtl.codepage = 1200;
            length = (int)SendMessageW(hEdit, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
            if (length <= start)
                return TRUE;

            deleteEnd = start + 1;
            ch = GetEditCharAt(hEdit, start);
            if (ch >= 0xD800 && ch <= 0xDBFF)
            {
                WCHAR next = GetEditCharAt(hEdit, start + 1);
                if (next >= 0xDC00 && next <= 0xDFFF)
                    deleteEnd = start + 2;
            }
        }
    }
    else
    {
        deleteEnd = end;
    }

    EditorReplaceSilently(hEdit, start, deleteEnd, L"");
    InvalidateLineNumbers();
    UpdateStatusBar();
    UpdateEditMenuState(g_hWndMain);
    return TRUE;
}

BOOL EditorHandleKeyDown(HWND hEdit, WPARAM wParam)
{
    BOOL shift;
    BOOL ctrl;
    BOOL alt;
    int start;
    int end;

    if (hEdit == NULL)
        return FALSE;

    if (wParam == VK_RETURN)
        return EditorHandleEnter(hEdit);

    if (wParam == VK_HOME)
        return EditorHandleHome(hEdit);

    if (wParam == VK_BACK)
        return EditorHandleBackspace(hEdit);

    if (wParam == VK_DELETE)
    {
        ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

        // Leave Ctrl+Delete/Alt+Delete to RichEdit (delete word etc.).
        if (ctrl || alt)
            return FALSE;

        // Shift+Delete is the default cut shortcut: it must copy to the clipboard
        // before removing the selection.
        if (shift)
        {
            GetEditSelection(hEdit, &start, &end);
            if (start == end)
                return TRUE;

            SendMessageW(hEdit, WM_CUT, 0, 0);
            InvalidateLineNumbers();
            UpdateStatusBar();
            UpdateEditMenuState(g_hWndMain);
            return TRUE;
        }

        return EditorHandleDelete(hEdit);
    }

    if (wParam == VK_INSERT)
    {
        ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

        if (alt)
            return FALSE;

        // Shift+Insert pastes and Ctrl+Insert copies (default keyboard shortcuts).
        if (shift && !ctrl)
        {
            SendMessageW(hEdit, WM_PASTE, 0, 0);
            InvalidateLineNumbers();
            UpdateStatusBar();
            UpdateEditMenuState(g_hWndMain);
            return TRUE;
        }

        if (ctrl && !shift)
        {
            SendMessageW(hEdit, WM_COPY, 0, 0);
            UpdateEditMenuState(g_hWndMain);
            return TRUE;
        }

        // Insert alone toggles Insert/Overwrite and changes the caret shape.
        if (!shift && !ctrl)
        {
            Document* pDoc = DocFromEdit(hEdit);

            if (pDoc != NULL)
            {
                NbDoc(pDoc)->bOverwrite = !NbDoc(pDoc)->bOverwrite;
                EditorUpdateCaretShape(hEdit);
            }
            return TRUE;
        }

        return FALSE;
    }

    if (wParam != VK_TAB)
        return FALSE;

    if (GetWindowLongPtrW(hEdit, GWL_STYLE) & ES_READONLY)
        return FALSE;

    shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    GetEditSelection(hEdit, &start, &end);

    if (!shift && start == end)
        return EditorHandleTabAtCaret(hEdit);

    // Without removing the WM_CHAR('\t') RichEdit would replace the selection with
    // a Tab right after our handling.
    RemovePendingChar(hEdit, L'\t');

    return EditorIndentBlock(hEdit, shift);
}


// ===========================================================================
// Word wrap.
// ===========================================================================

// In an empty file RichEdit keeps the horizontal scrollbar visible because of
// WS_HSCROLL. The style is removed while there is no content (or while word wrap
// is on) and restored when text appears.
void EditorUpdateHorizontalScrollBar(HWND hEdit)
{
    GETTEXTLENGTHEX gtl = { GTL_DEFAULT | GTL_NUMCHARS, 1200 };
    LONG_PTR style;
    LONG_PTR wanted;
    int textLen;

    if (hEdit == NULL || !IsWindow(hEdit))
        return;

    textLen = (int)SendMessageW(hEdit, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);

    style = GetWindowLongPtrW(hEdit, GWL_STYLE);
    wanted = style;

    if (!g_settings.wordWrap && textLen > 0)
        wanted |= WS_HSCROLL | ES_AUTOHSCROLL;
    else
        wanted &= ~(WS_HSCROLL | ES_AUTOHSCROLL);

    if (wanted == style)
        return;

    SetWindowLongPtrW(hEdit, GWL_STYLE, wanted);
    SetWindowPos(hEdit, NULL, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
}

// In RichEdit the style alone does not control wrapping: EM_SETTARGETDEVICE must
// be sent with lParam 0 (wrap to the window) or 1 (no wrap).
void EditorApplyWordWrapTo(HWND hEdit, BOOL bWrap)
{
    if (hEdit == NULL)
        return;

    SendMessageW(hEdit, EM_SETTARGETDEVICE, 0, bWrap ? 0 : 1);
    EditorUpdateHorizontalScrollBar(hEdit);
    InvalidateRect(hEdit, NULL, TRUE);
}

void EditorApplyWordWrap(BOOL bWrap)
{
    size_t i;

    for (i = 0; i < g_documents.size(); ++i)
        EditorApplyWordWrapTo(g_documents[i]->hEdit, bWrap);
}