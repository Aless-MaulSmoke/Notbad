#include "notbad.h"
#include "window_nb.h"
#include "editor_nb.h"
#include <commctrl.h>
#include <richedit.h>
#include <shlobj.h>
#include <shlguid.h>
#include <shobjidl.h>
#include <algorithm>
#include <string>
#include <vector>

// After an Undo, RichEdit usually restores the selection of the undone range.
// The user expects the restored text to appear normally, with the caret at the start.
static void CollapseSelectionAfterUndo(HWND hEdit)
{
    CHARRANGE cr = {};

    if (hEdit == NULL)
        return;

    SendMessageW(hEdit, EM_EXGETSEL, 0, (LPARAM)&cr);
    if (cr.cpMax > cr.cpMin)
        SendMessageW(hEdit, EM_SETSEL, cr.cpMin, cr.cpMin);
}

#define TREE_SPLITTER_WIDTH  5
#define TREE_MIN_WIDTH       100
#define EDITOR_MIN_WIDTH     150

static BOOL g_bTreeDrag = FALSE;
static int  g_treeDragOffset = 0;

// Moves/resizes a child inside a batch. If the batch does not exist (or fails),
// falls back to a direct SetWindowPos.
//
// SWP_NOCOPYBITS: without it, Windows copies the old client image to the new
// position and only invalidates the new part. On RichEdit (which reflows text
// when the width changes) and on the gutter this left "ghosts" of the previous
// content during the TreeView splitter drag; with the flag each child
// invalidates and repaints its whole client, once per movement.
static HDWP DeferMove(HDWP hdwp, HWND hWnd, int x, int y, int cx, int cy)
{
    const UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS;

    if (hdwp == NULL)
    {
        SetWindowPos(hWnd, NULL, x, y, cx, cy, flags);
        return NULL;
    }

    return DeferWindowPos(hdwp, hWnd, NULL, x, y, cx, cy, flags);
}

static void LayoutChildren(HWND hWnd)
{
    RECT rc;
    int statusHeight = 0;
    int tabHeight = 0;
    int treeWidth = 0;
    int gutterWidth = 0;
    int contentBottom;
    size_t i;

    GetClientRect(hWnd, &rc);

    if (g_hWndStatus != NULL && g_settings.statusBar)
    {
        RECT rcStatus;
        GetWindowRect(g_hWndStatus, &rcStatus);
        statusHeight = rcStatus.bottom - rcStatus.top;

        if (!g_bTreeDrag)
        {
            SendMessageW(g_hWndStatus, WM_SIZE, 0, 0);
            SetWindowPos(g_hWndStatus, NULL, 0, rc.bottom - statusHeight,
                         rc.right, statusHeight, SWP_NOZORDER);
            NbStatusBarUpdateParts(rc.right);
        }
    }

    tabHeight = NbTabsHeight();
    if (g_hWndTabs != NULL && !g_bTreeDrag)
    {
        SetWindowPos(g_hWndTabs, NULL, 0, 0, rc.right, tabHeight,
                     SWP_NOZORDER);
    }

    contentBottom = rc.bottom - statusHeight;
    if (contentBottom < tabHeight)
        contentBottom = tabHeight;

    if (IsTreeVisible())
        treeWidth = ClampTreeWidth(g_settings.treeWidth, rc.right) +
                    TREE_SPLITTER_WIDTH;

    if (g_hWndLineNumbers != NULL && g_settings.showLineNumbers)
        gutterWidth = NbLineNumbersWidth();

    int contentHeight = contentBottom - tabHeight;
    int editorX = treeWidth + gutterWidth;
    int editorWidth = rc.right - editorX;

    if (contentHeight < 0)
        contentHeight = 0;
    if (editorWidth < 0)
        editorWidth = 0;

    HDWP hdwp = BeginDeferWindowPos((int)g_documents.size() + 2);

    if (g_hWndTree != NULL)
    {
        hdwp = DeferMove(hdwp, g_hWndTree, 0, tabHeight,
                         treeWidth > 0 ? treeWidth - TREE_SPLITTER_WIDTH : 0,
                         contentHeight);
    }

    if (g_hWndLineNumbers != NULL)
    {
        hdwp = DeferMove(hdwp, g_hWndLineNumbers, treeWidth, tabHeight,
                         gutterWidth, contentHeight);
    }

    for (i = 0; i < g_documents.size(); ++i)
    {
        // During the splitter drag only the visible tab is resized; hidden ones
        // are adjusted on mouse release or on DocActivate.
        if (g_bTreeDrag && g_documents[i] != g_pActiveDoc)
            continue;

        hdwp = DeferMove(hdwp, g_documents[i]->hEdit, editorX, tabHeight,
                         editorWidth, contentHeight);
    }

    if (hdwp != NULL)
        EndDeferWindowPos(hdwp);

    // During the splitter drag, paint the TreeView, gutter and editor at the
    // same time (instead of each in its own WM_PAINT, at different moments), so
    // one does not lag behind the other and look like flicker.
    if (g_bTreeDrag)
    {
        RedrawWindow(hWnd, NULL, NULL, RDW_UPDATENOW | RDW_ALLCHILDREN);
    }
}

void LayoutMainWindow(void)
{
    LayoutChildren(g_hWndMain);
}

static int TrimTrailingSpaces(LPWSTR lpText, int nLen)
{
    while (nLen > 0 && lpText[nLen - 1] == L' ')
        --nLen;

    return nLen;
}

// Widens a popup menu by appending spaces to the widest item. The popup's
// natural width is estimated from the text width plus the theme margin; the
// extra spaces make the menu grow without changing the look of the other items.
static void WidenMenuByPercent(HMENU hMenu, int nPercent)
{
    HDC hdc;
    HGDIOBJ hOldFont;
    SIZE spaceSize = {};
    SIZE labelSize;
    SIZE accelSize;
    WCHAR szText[512];
    WCHAR szNew[1024];
    WCHAR* pTab;
    int count;
    int i;
    int len;
    int labelLen;
    int accelLen;
    int maxRow = 0;
    int maxItem = -1;
    int menuHeight;
    int margin;
    int extra;
    int spaces;

    if (hMenu == NULL || nPercent <= 0)
        return;

    count = GetMenuItemCount(hMenu);
    if (count <= 0)
        return;

    hdc = GetDC(NULL);
    if (hdc == NULL)
        return;

    hOldFont = SelectObject(hdc, g_hFontMenu != NULL ? (HGDIOBJ)g_hFontMenu
                                                    : GetStockObject(DEFAULT_GUI_FONT));
    GetTextExtentPoint32W(hdc, L" ", 1, &spaceSize);

    for (i = 0; i < count; ++i)
    {
        len = GetMenuStringW(hMenu, (UINT)i, szText, ARRAYSIZE(szText), MF_BYPOSITION);
        if (len <= 0)
            continue;

        pTab = wcschr(szText, L'\t');
        labelLen = pTab != NULL ? (int)(pTab - szText) : len;
        accelLen = pTab != NULL ? len - labelLen - 1 : 0;
        labelLen = TrimTrailingSpaces(szText, labelLen);

        labelSize.cx = 0;
        accelSize.cx = 0;
        if (labelLen > 0)
            GetTextExtentPoint32W(hdc, szText, labelLen, &labelSize);
        if (accelLen > 0)
            GetTextExtentPoint32W(hdc, pTab + 1, accelLen, &accelSize);

        if (labelSize.cx + accelSize.cx > maxRow)
        {
            maxRow = labelSize.cx + accelSize.cx;
            maxItem = i;
        }
    }

    SelectObject(hdc, hOldFont);
    ReleaseDC(NULL, hdc);

    if (maxItem < 0 || spaceSize.cx <= 0)
        return;

    menuHeight = GetSystemMetrics(SM_CYMENU);
    margin = (menuHeight * 31) / 10;
    extra = ((maxRow + margin) * nPercent) / 100;
    spaces = (extra + spaceSize.cx - 1) / spaceSize.cx;
    if (spaces <= 0 || spaces > 256)
        return;

    len = GetMenuStringW(hMenu, (UINT)maxItem, szText, ARRAYSIZE(szText), MF_BYPOSITION);
    if (len <= 0)
        return;

    pTab = wcschr(szText, L'\t');
    labelLen = pTab != NULL ? (int)(pTab - szText) : len;
    labelLen = TrimTrailingSpaces(szText, labelLen);

    if (spaces + len >= (int)ARRAYSIZE(szNew))
        return;

    memcpy(szNew, szText, (size_t)labelLen * sizeof(WCHAR));
    for (i = 0; i < spaces; ++i)
        szNew[labelLen + i] = L' ';

    if (pTab != NULL)
    {
        int tailLen = len - labelLen;

        memcpy(szNew + labelLen + spaces, pTab, (size_t)tailLen * sizeof(WCHAR));
        szNew[labelLen + spaces + tailLen] = L'\0';
    }
    else
    {
        szNew[labelLen + spaces] = L'\0';
    }

    {
        MENUITEMINFOW mii = {};

        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_STRING;
        mii.dwTypeData = szNew;
        SetMenuItemInfoW(hMenu, (UINT)maxItem, TRUE, &mii);
    }
}

BOOL CreateNotbadWindow(HINSTANCE hInstance, int nCmdShow, LPCWSTR lpFilePath)
{
    int x = CW_USEDEFAULT;
    int y = CW_USEDEFAULT;
    int cx = CW_USEDEFAULT;
    int cy = CW_USEDEFAULT;

    if (g_settings.hasWindowRect)
    {
        x = g_settings.windowRect.left;
        y = g_settings.windowRect.top;
        cx = g_settings.windowRect.right - g_settings.windowRect.left;
        cy = g_settings.windowRect.bottom - g_settings.windowRect.top;
    }

    g_hWndMain = CreateWindowExW(WS_EX_ACCEPTFILES,
                                 NOTBAD_CLASS, NOTBAD_NAME,
                                 WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                 x, y, cx, cy,
                                 NULL, NULL, hInstance, NULL);

    if (g_hWndMain == NULL)
        return FALSE;

    g_hMenu = GetMenu(g_hWndMain);
    LangApplyMenu(g_hWndMain);

    // The Format menu is often too narrow for long translations.
    WidenMenuByPercent(GetSubMenu(g_hMenu, 2), 50);
    DrawMenuBar(g_hWndMain);

    ShowWindow(g_hWndMain, nCmdShow);

    EditorNew();

    if (lpFilePath != NULL && lpFilePath[0] != L'\0')
        DocLoad(g_pActiveDoc, lpFilePath);

    // Reopen the file tree as it was when the program was closed.
    RestoreSavedFileTree();

    // Apply the indentation loaded from the registry to the initial document.
    EditorApplyIndentation();

    UpdateWindow(g_hWndMain);
    UpdateWindowTitle();
    UpdateStatusBar();

    return TRUE;
}

void UpdateWindowTitle(void)
{
    WCHAR szTitle[MAX_FILE_PATH + 64];
    WCHAR szName[MAX_PATH];

    if (g_pActiveDoc == NULL)
    {
        SetWindowTextW(g_hWndMain, NOTBAD_NAME);
        return;
    }

    DocGetDisplayName(g_pActiveDoc, szName, ARRAYSIZE(szName));

    StringCchPrintfW(szTitle, ARRAYSIZE(szTitle), L"%s%s - %s",
                     EditorIsModified() ? L"*" : L"",
                     szName, NOTBAD_NAME);

    SetWindowTextW(g_hWndMain, szTitle);
}

void UpdateEditMenuState(HWND hWnd)
{
    HMENU hMenu = GetMenu(hWnd);
    BOOL hasDoc;
    BOOL canUndo;
    BOOL canPaste;
    BOOL hasSelection;
    BOOL anyModified = FALSE;
    CHARRANGE cr = {};
    size_t tabCount;
    size_t i;

    if (hMenu == NULL)
        return;

    hasDoc = (g_pActiveDoc != NULL && g_hWndEdit != NULL);
    tabCount = g_documents.size();

    for (i = 0; i < g_documents.size(); ++i)
    {
        if (SendMessageW(g_documents[i]->hEdit, EM_GETMODIFY, 0, 0))
        {
            anyModified = TRUE;
            break;
        }
    }

    if (hasDoc)
        SendMessageW(g_hWndEdit, EM_EXGETSEL, 0, (LPARAM)&cr);
    hasSelection = (cr.cpMax > cr.cpMin);
    canUndo = hasDoc && (BOOL)SendMessageW(g_hWndEdit, EM_CANUNDO, 0, 0);
    canPaste = IsClipboardFormatAvailable(CF_UNICODETEXT) ||
               IsClipboardFormatAvailable(CF_TEXT);

    EnableMenuItem(hMenu, IDM_UNDO, canUndo ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(hMenu, IDM_CUT, hasSelection ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(hMenu, IDM_COPY, hasSelection ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(hMenu, IDM_PASTE, canPaste ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(hMenu, IDM_DELETE, hasSelection ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(hMenu, IDM_FINDNEXT, MF_ENABLED);
    EnableMenuItem(hMenu, IDM_SAVEALL, anyModified ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(hMenu, IDM_CLOSETAB, hasDoc ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(hMenu, IDM_NEXT_TAB, tabCount > 1 ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(hMenu, IDM_PREV_TAB, tabCount > 1 ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(hMenu, IDM_TREE, g_hWndTree != NULL ? MF_ENABLED : MF_GRAYED);

    CheckMenuItem(hMenu, IDM_WORDWRAP,
                  MF_BYCOMMAND | (g_settings.wordWrap ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu, IDM_STATUS,
                  MF_BYCOMMAND | (g_settings.statusBar ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu, IDM_TREE,
                  MF_BYCOMMAND | (g_hWndTree != NULL && IsWindowVisible(g_hWndTree)
                                  ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu, IDM_LINENUMBERS,
                  MF_BYCOMMAND | (g_settings.showLineNumbers ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu, IDM_HIGHLIGHTLINE,
                  MF_BYCOMMAND | (g_settings.highlightCurrentLine ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu, IDM_HIGHLIGHTCODE,
                  MF_BYCOMMAND | (g_settings.codeHighlighting ? MF_CHECKED : MF_UNCHECKED));

    // Format > Encoding: marks the active document encoding. If it is one the
    // menu does not offer (UTF-16 BE, OEM...), no item is marked.
    {
        TextEncoding docEnc = hasDoc ? g_pActiveDoc->encoding : ENC_UTF8;

        EnableMenuItem(hMenu, IDM_ENC_ANSI, hasDoc ? MF_ENABLED : MF_GRAYED);
        EnableMenuItem(hMenu, IDM_ENC_UTF8, hasDoc ? MF_ENABLED : MF_GRAYED);
        EnableMenuItem(hMenu, IDM_ENC_UTF8BOM, hasDoc ? MF_ENABLED : MF_GRAYED);
        EnableMenuItem(hMenu, IDM_ENC_UTF16LE, hasDoc ? MF_ENABLED : MF_GRAYED);
        CheckMenuItem(hMenu, IDM_ENC_ANSI,
                      MF_BYCOMMAND | (hasDoc && docEnc == ENC_ANSI ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(hMenu, IDM_ENC_UTF8,
                      MF_BYCOMMAND | (hasDoc && docEnc == ENC_UTF8 ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(hMenu, IDM_ENC_UTF8BOM,
                      MF_BYCOMMAND | (hasDoc && docEnc == ENC_UTF8_BOM ? MF_CHECKED : MF_UNCHECKED));
        CheckMenuItem(hMenu, IDM_ENC_UTF16LE,
                      MF_BYCOMMAND | (hasDoc && docEnc == ENC_UTF16LE ? MF_CHECKED : MF_UNCHECKED));
    }
}

static void ToggleStatusBar(void)
{
    g_settings.statusBar = !g_settings.statusBar;
    ShowWindow(g_hWndStatus, g_settings.statusBar ? SW_SHOW : SW_HIDE);
    LayoutChildren(g_hWndMain);
    UpdateStatusBar();
    SettingsSave();
}

LRESULT CALLBACK NotbadWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    LRESULT nbResult = 0;

    if (NbHandleMessage(hWnd, msg, wParam, lParam, &nbResult))
        return nbResult;

    switch (msg)
    {
    case WM_CREATE:
        g_hWndMain = hWnd;
        NbInit(hWnd);
        NbStatusBarCreate(hWnd);
        NbTabsCreate(hWnd);
        NbLineNumbersCreate(hWnd);
        LayoutChildren(hWnd);
        DragAcceptFiles(hWnd, TRUE);
        AddClipboardFormatListener(hWnd);
        return 0;

    case WM_SIZE:
        LayoutChildren(hWnd);
        NbOnSize();
        return 0;

    case WM_ERASEBKGND:
    {
        RECT rcClient;
        GetClientRect(hWnd, &rcClient);
        FillRect((HDC)wParam, &rcClient, (HBRUSH)(COLOR_BTNFACE + 1));
        return 1;
    }

    case WM_SETCURSOR:
    {
        RECT rcSplit;
        POINT pt;

        if (LOWORD(lParam) == HTCLIENT)
        {
            GetCursorPos(&pt);
            ScreenToClient(hWnd, &pt);
            if (g_bTreeDrag ||
                (GetTreeSplitterRect(&rcSplit) && PtInRect(&rcSplit, pt)))
            {
                SetCursor(LoadCursorW(NULL, IDC_SIZEWE));
                return TRUE;
            }
        }
        break;
    }

    case WM_LBUTTONDOWN:
    {
        RECT rcSplit;
        POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };

        if (GetTreeSplitterRect(&rcSplit) && PtInRect(&rcSplit, pt))
        {
            g_bTreeDrag = TRUE;
            g_treeDragOffset = pt.x - rcSplit.left;
            SetCapture(hWnd);
            return 0;
        }
        break;
    }

    case WM_MOUSEMOVE:
        if (g_bTreeDrag)
        {
            RECT rcClient;
            int width = (short)LOWORD(lParam) - g_treeDragOffset;

            GetClientRect(hWnd, &rcClient);
            width = ClampTreeWidth(width, rcClient.right);
            if (width != g_settings.treeWidth)
            {
                g_settings.treeWidth = width;
                LayoutChildren(hWnd);
            }
            return 0;
        }
        break;

    case WM_LBUTTONUP:
        if (g_bTreeDrag)
        {
            ReleaseCapture();   // fires WM_CAPTURECHANGED (g_bTreeDrag = FALSE)
            LayoutChildren(hWnd);
            InvalidateLineNumbers();
            SettingsSave();
            return 0;
        }
        break;

    case WM_CAPTURECHANGED:
        g_bTreeDrag = FALSE;
        break;

    case WM_SETTINGCHANGE:
        if (wParam == SPI_SETNONCLIENTMETRICS || wParam == 0)
        {
            HFONT hOldMenuFont = g_hFontMenu;

            if (SettingsRefreshMenuFont())
            {
                if (g_hWndTree != NULL)
                    SendMessageW(g_hWndTree, WM_SETFONT, (WPARAM)g_hFontMenu, TRUE);
                NbTabsApplyFont();
                if (hOldMenuFont != NULL)
                    DeleteObject(hOldMenuFont);
                LayoutChildren(hWnd);
            }
        }
        break;

    case WM_ACTIVATEAPP:
        // When focus returns to Notbad, re-read the tree folders.
        if (wParam && g_hWndTree != NULL && IsWindowVisible(g_hWndTree))
            RefreshFileTree();
        break;

    case WM_SETFOCUS:
        if (g_hWndEdit != NULL)
            SetFocus(g_hWndEdit);
        return 0;

    // Fallback: if WM_CONTEXTMENU reaches the main window instead of the
    // RichEdit, show the menu only when the target is the active editor.
    case WM_CONTEXTMENU:
        if (g_hWndEdit != NULL)
        {
            if (lParam == (LPARAM)-1)
            {
                if (GetFocus() == g_hWndEdit)
                {
                    NbShowRichEditContextMenu(g_hWndEdit, lParam);
                    return 0;
                }
            }
            else
            {
                POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };

                if (WindowFromPoint(pt) == g_hWndEdit)
                {
                    NbShowRichEditContextMenu(g_hWndEdit, lParam);
                    return 0;
                }
            }
        }
        break;

    case WM_COMMAND:
    {
        UINT id = LOWORD(wParam);

        switch (id)
        {
        case IDM_NEW:
            EditorNew();
            return 0;

        case IDM_OPEN:
        {
            WCHAR szFile[MAX_FILE_PATH] = {};
            WCHAR szFilter[512];
            WCHAR szText[128];
            WCHAR szAll[128];

            LoadStringResource(IDS_FILTER_TEXT, szText, ARRAYSIZE(szText));
            LoadStringResource(IDS_FILTER_ALL, szAll, ARRAYSIZE(szAll));

            StringCchPrintfW(szFilter, ARRAYSIZE(szFilter),
                             L"%s%c*.txt%c%s%c*.*%c",
                             szText, L'\0', L'\0', szAll, L'\0', L'\0');

            OPENFILENAMEW ofn = {};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = hWnd;
            ofn.lpstrFilter = szFilter;
            ofn.lpstrFile = szFile;
            ofn.nMaxFile = ARRAYSIZE(szFile);
            ofn.lpstrDefExt = L"txt";
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER;

            if (GetOpenFileNameW(&ofn))
                EditorOpen(szFile);
            return 0;
        }

        case IDM_SAVE:
            EditorSave(FALSE);
            return 0;

        case IDM_SAVEAS:
            EditorSave(TRUE);
            return 0;

        case IDM_PAGESETUP:
            DoPageSetup(hWnd);
            return 0;

        case IDM_PRINT:
            DoPrint(hWnd);
            return 0;

        case IDM_EXIT:
            SendMessageW(hWnd, WM_CLOSE, 0, 0);
            return 0;

        case IDM_UNDO:
            if (g_hWndEdit != NULL)
            {
                Document* pDoc = DocFromEdit(g_hWndEdit);

                // Replace All across all tabs is a single action: undo it in each
                // marked tab and clear the marks.
                if (pDoc != NULL && NbDoc(pDoc)->bReplaceAllPending)
                {
                    size_t i;

                    for (i = 0; i < g_documents.size(); ++i)
                    {
                        Document* pUndoDoc = g_documents[i];

                        if (!NbDoc(pUndoDoc)->bReplaceAllPending)
                            continue;

                        NbDoc(pUndoDoc)->bReplaceAllPending = FALSE;
                        SendMessageW(pUndoDoc->hEdit, EM_UNDO, 0, 0);
                        CollapseSelectionAfterUndo(pUndoDoc->hEdit);
                        EditorRestartUniversalHighlight(pUndoDoc, FALSE);
                        EditorUpdateCurrentLineHighlight(pUndoDoc->hEdit);
                        DocUpdateTabTitle(pUndoDoc);
                    }
                }
                else
                {
                    SendMessageW(g_hWndEdit, EM_UNDO, 0, 0);
                    CollapseSelectionAfterUndo(g_hWndEdit);
                }

                // Force the caret to redraw in the correct format immediately
                EditorUpdateCaretShape(g_hWndEdit);

                // Undo can change several lines at once; the edit state only
                // covers the current paragraph, so redo the viewport.
                if (pDoc != NULL)
                {
                    EditorRestartUniversalHighlight(pDoc, FALSE);
                    EditorProcessViewportHighlight();
                }
            }
            UpdateWindowTitle();
            UpdateStatusBar();
            UpdateEditMenuState(g_hWndMain);
            return 0;

        case IDM_CUT:
            if (g_hWndEdit != NULL)
                SendMessageW(g_hWndEdit, WM_CUT, 0, 0);
            return 0;

        case IDM_COPY:
            if (g_hWndEdit != NULL)
                SendMessageW(g_hWndEdit, WM_COPY, 0, 0);
            return 0;

        case IDM_PASTE:
            if (g_hWndEdit != NULL)
                SendMessageW(g_hWndEdit, WM_PASTE, 0, 0);
            return 0;

        case IDM_DELETE:
            if (g_hWndEdit != NULL)
                SendMessageW(g_hWndEdit, WM_CLEAR, 0, 0);
            return 0;

        case IDM_GOTO:
            EditorGoToLine();
            return 0;

        case IDM_SELECTALL:
            EditorSelectAll();
            return 0;

        case IDM_TIMEDATE:
            EditorInsertTimeDate();
            return 0;

        case IDM_FONT:
        {
            CHOOSEFONTW cf = {};
            cf.lStructSize = sizeof(cf);
            cf.hwndOwner = hWnd;
            cf.lpLogFont = &g_settings.logFont;
            cf.Flags = CF_SCREENFONTS | CF_INITTOLOGFONTSTRUCT | CF_NOVERTFONTS;

            if (ChooseFontW(&cf))
            {
                HFONT hFont = CreateFontIndirectW(&g_settings.logFont);
                if (hFont != NULL)
                {
                    if (g_hFont != NULL)
                        DeleteObject(g_hFont);
                    g_hFont = hFont;
                    EditorSetFont(g_hFont);
                    if (g_hWndLineNumbers != NULL)
                        SendMessageW(g_hWndLineNumbers, WM_SETFONT, (WPARAM)g_hFont, TRUE);
                    LayoutMainWindow();
                    InvalidateLineNumbers();
                    SettingsSaveFont();
                }
            }
            return 0;
        }

        case IDM_STATUS:
            ToggleStatusBar();
            return 0;

        case IDM_HELP:
            ShowHelp(hWnd);
            return 0;

        case IDM_ABOUT:
            ShowAboutDialog(hWnd);
            return 0;

        default:
            break;
        }
        break;
    }

    case WM_INITMENUPOPUP:
        UpdateEditMenuState(hWnd);
        return 0;

    case WM_QUERYENDSESSION:
        return DocQuerySaveAllChanges() ? TRUE : FALSE;

    case WM_CLOSE:
        if (DocQuerySaveAllChanges())
            DestroyWindow(hWnd);
        return 0;

    case WM_DESTROY:
        NbShutdown(hWnd);
        SaveFileTreeState();
        ClearFileTree();
        g_hWndTree = NULL;
        NbLineNumbersCleanup();
        DocDestroyAll();
        SettingsSaveWindowPlacement(hWnd);
        SettingsSave();
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }

    return DefWindowProcW(hWnd, msg, wParam, lParam);
}
