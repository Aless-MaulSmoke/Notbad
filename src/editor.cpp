#include "notbad.h"
#include "editor_nb.h"
#include <string.h>
#include <string>
#include <ole2.h>
#include <richedit.h>
#include <richole.h>
#include <tom.h>


void GetEditSelection(HWND hEdit, int* pStart, int* pEnd)
{
    CHARRANGE cr = {};

    // EM_GETSEL returns only 16 bits per position (breaks above 64K chars).
    SendMessageW(hEdit, EM_EXGETSEL, 0, (LPARAM)&cr);

    *pStart = (int)cr.cpMin;
    *pEnd = (int)cr.cpMax;
}

static int GetEditLineStart(HWND hEdit, int index)
{
    int line = (int)SendMessageW(hEdit, EM_LINEFROMCHAR, index, 0);
    int start;

    if (line < 0)
        return 0;

    start = (int)SendMessageW(hEdit, EM_LINEINDEX, line, 0);
    return start < 0 ? 0 : start;
}

WCHAR GetEditCharAt(HWND hEdit, int index)
{
    TEXTRANGEW range = {};
    WCHAR szChar[2] = {};

    if (index < 0)
        return L'\0';

    range.chrg.cpMin = index;
    range.chrg.cpMax = index + 1;
    range.lpstrText = szChar;
    SendMessageW(hEdit, EM_GETTEXTRANGE, 0, (LPARAM)&range);

    return szChar[0];
}

int GetTabWidth(void)
{
    return g_settings.tabWidth > 0 ? g_settings.tabWidth : 4;
}

void EditorNew(void)
{
    DocCreate();
}

// Drag-and-drop open: if the file is already open, activate the existing tab
// instead of creating another one. If that tab has unsaved changes, ask whether
// to reload the file and discard them; "No" keeps the tab active with its
// current changes.
BOOL EditorOpenDropped(LPCWSTR lpFileName)
{
    Document* pDoc = DocFindByPath(lpFileName);
    WCHAR szFormat[512];
    WCHAR szName[MAX_PATH];
    WCHAR szMessage[1024];

    if (pDoc == NULL)
        return EditorOpen(lpFileName);

    // Show the tab first so the user can see which file it is.
    DocActivate(pDoc);

    if (!SendMessageW(pDoc->hEdit, EM_GETMODIFY, 0, 0))
        return TRUE;

    DocGetDisplayName(pDoc, szName, ARRAYSIZE(szName));
    LoadStringResource(IDS_REOPEN_DIRTY, szFormat, ARRAYSIZE(szFormat));
    StringCchPrintfW(szMessage, ARRAYSIZE(szMessage), szFormat, szName);

    if (MessageBoxW(g_hWndMain, szMessage, NOTBAD_NAME,
                    MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
        return TRUE;

    // DocLoad replaces the text only after the file is read successfully; if
    // reading fails, it shows the error and the tab is left as it was.
    return DocLoad(pDoc, pDoc->szFilePath);
}

BOOL EditorOpen(LPCWSTR lpFileName)
{
    Document* pDoc = DocCreate();

    if (pDoc == NULL)
        return FALSE;

    if (!DocLoad(pDoc, lpFileName))
    {
        DocDestroy(pDoc);

        if (g_documents.empty())
            DocCreate();

        return FALSE;
    }

    return TRUE;
}

BOOL EditorSave(BOOL bSaveAs)
{
    return DocSave(g_pActiveDoc, bSaveAs);
}

BOOL EditorSaveFile(LPCWSTR lpFileName)
{
    return DocSaveFile(g_pActiveDoc, lpFileName);
}

BOOL EditorQuerySaveChanges(void)
{
    return DocQuerySaveChanges(g_pActiveDoc);
}

void EditorSetModified(BOOL bModified)
{
    if (g_hWndEdit != NULL)
        SendMessageW(g_hWndEdit, EM_SETMODIFY, bModified, 0);
}

BOOL EditorIsModified(void)
{
    if (g_hWndEdit == NULL)
        return FALSE;
    return (BOOL)SendMessageW(g_hWndEdit, EM_GETMODIFY, 0, 0);
}

// Zoom (Ctrl+wheel) belongs to the RichEdit, i.e. to each tab. Like the font,
// it must apply to every tab: the last chosen zoom is stored and replicated to
// the others. 0/0 means zoom off (100%).
static int s_zoomNum = 0;
static int s_zoomDen = 0;

static void EditorReadZoom(HWND hEdit, int* pNum, int* pDen)
{
    int num = 0;
    int den = 0;

    SendMessageW(hEdit, EM_GETZOOM, (WPARAM)&num, (LPARAM)&den);
    if (num <= 0 || den <= 0)
    {
        num = 0;
        den = 0;
    }

    *pNum = num;
    *pDen = den;
}

// Applies the global zoom to an editor if it differs.
void EditorApplyGlobalZoomTo(HWND hEdit)
{
    int num;
    int den;

    if (hEdit == NULL || !IsWindow(hEdit))
        return;

    EditorReadZoom(hEdit, &num, &den);
    if (num == s_zoomNum && den == s_zoomDen)
        return;

    SendMessageW(hEdit, EM_SETZOOM, (WPARAM)s_zoomNum, (LPARAM)s_zoomDen);
}

// Adopts the zoom of hSource as the global zoom and replicates it to the other
// tabs.
void EditorSyncZoomFrom(HWND hSource)
{
    size_t i;

    if (hSource == NULL || !IsWindow(hSource))
        return;

    EditorReadZoom(hSource, &s_zoomNum, &s_zoomDen);

    for (i = 0; i < g_documents.size(); ++i)
    {
        NbDoc(g_documents[i])->bCodeHighlightViewValid = FALSE;

        if (g_documents[i]->hEdit != hSource)
            EditorApplyGlobalZoomTo(g_documents[i]->hEdit);
    }
}

// Applies the global zoom to every tab and refreshes what depends on the scale.
static void EditorApplyZoomToAll(void)
{
    size_t i;

    for (i = 0; i < g_documents.size(); ++i)
    {
        NbDoc(g_documents[i])->bCodeHighlightViewValid = FALSE;
        EditorApplyGlobalZoomTo(g_documents[i]->hEdit);
    }

    InvalidateLineNumbers();

    if (g_hWndEdit != NULL)
    {
        EditorUpdateCurrentLineHighlight(g_hWndEdit);
        EditorUpdateCaretShape(g_hWndEdit);
    }

    if (g_pActiveDoc != NULL)
    {
        EditorRestartUniversalHighlight(g_pActiveDoc, FALSE);
        EditorProcessViewportHighlight();
    }
}

// Zoom step through the known levels (Ctrl++ / Ctrl+-). 0/0 turns zoom off.
void EditorZoom(int direction)
{
    static const int levels[] = { 50, 75, 100, 125, 150, 200, 300, 400 };
    int num = 0;
    int den = 0;
    int percent = 100;
    int target;
    size_t i;

    if (g_hWndEdit == NULL || !IsWindow(g_hWndEdit))
        return;

    EditorReadZoom(g_hWndEdit, &num, &den);
    if (num > 0 && den > 0)
        percent = MulDiv(num, 100, den);

    if (direction > 0)
    {
        target = levels[ARRAYSIZE(levels) - 1];
        for (i = 0; i < ARRAYSIZE(levels); ++i)
        {
            if (levels[i] > percent)
            {
                target = levels[i];
                break;
            }
        }
    }
    else
    {
        target = levels[0];
        for (i = 0; i < ARRAYSIZE(levels); ++i)
        {
            if (levels[i] < percent)
                target = levels[i];
        }
    }

    if (target == 100)
    {
        s_zoomNum = 0;
        s_zoomDen = 0;
    }
    else
    {
        s_zoomNum = target;
        s_zoomDen = 100;
    }

    EditorApplyZoomToAll();
}

void EditorZoomReset(void)
{
    if (g_hWndEdit == NULL || !IsWindow(g_hWndEdit))
        return;

    s_zoomNum = 0;
    s_zoomDen = 0;
    EditorApplyZoomToAll();
}

void EditorSetFont(HFONT hFont)
{
    size_t i;

    if (hFont == NULL)
        return;

    // Store the current zoom (from the active tab) before changing the font.
    EditorSyncZoomFrom(g_hWndEdit);

    for (i = 0; i < g_documents.size(); ++i)
        SendMessageW(g_documents[i]->hEdit, WM_SETFONT, (WPARAM)hFont, TRUE);

    // The font and zoom apply to every tab, including hidden ones.
    for (i = 0; i < g_documents.size(); ++i)
        EditorApplyGlobalZoomTo(g_documents[i]->hEdit);

    // The tab width depends on the width of a space in the current font.
    EditorApplyTabWidth();

    // WM_SETFONT restores the default character format for all text and clears
    // the highlighting bold/italic. Restart the scan: the active tab is redone
    // now and the hidden ones adjust on DocActivate.
    if (g_settings.codeHighlighting)
    {
        EditorCancelUniversalHighlight();

        for (i = 0; i < g_documents.size(); ++i)
            NbDoc(g_documents[i])->bCodeHighlightSynced = FALSE;

        if (g_pActiveDoc != NULL)
        {
            EditorSyncUniversalHighlight(g_pActiveDoc);
            EditorUpdateCurrentLineHighlight(g_pActiveDoc->hEdit);
        }
    }
}

// Sets the visual width of the Tab character (N spaces of the current font)
// through ITextDocument::DefaultTabStop. Does not touch the text, the undo
// state or the modified flag.
void EditorApplyTabWidthTo(HWND hEdit)
{
    IRichEditOle* pOle = NULL;
    ITextDocument* pTextDoc = NULL;
    HDC hdc;
    HGDIOBJ oldFont;
    SIZE size = {};
    int dpi;

    if (hEdit == NULL)
        return;

    hdc = GetDC(hEdit);
    if (hdc == NULL)
        return;

    oldFont = SelectObject(hdc, g_hFont != NULL ? (HGDIOBJ)g_hFont
                                                : GetStockObject(SYSTEM_FIXED_FONT));
    GetTextExtentPoint32W(hdc, L" ", 1, &size);
    dpi = GetDeviceCaps(hdc, LOGPIXELSX);
    SelectObject(hdc, oldFont);
    ReleaseDC(hEdit, hdc);

    if (size.cx <= 0 || dpi <= 0)
        return;

    if (SendMessageW(hEdit, EM_GETOLEINTERFACE, 0, (LPARAM)&pOle) && pOle != NULL)
    {
        if (SUCCEEDED(pOle->QueryInterface(__uuidof(ITextDocument), (void**)&pTextDoc)) &&
            pTextDoc != NULL)
        {
            pTextDoc->SetDefaultTabStop((float)(size.cx * GetTabWidth()) * 72.0f / (float)dpi);
            pTextDoc->Release();
        }
        pOle->Release();
    }
}

void EditorApplyTabWidth(void)
{
    size_t i;

    for (i = 0; i < g_documents.size(); ++i)
        EditorApplyTabWidthTo(g_documents[i]->hEdit);
}

// Logical line (paragraph) number that contains charIndex, 1-based.
// EM_GETLINECOUNT/EM_LINEINDEX count physical lines (word-wrap breaks), but the
// displayed numbering must skip continuations. The TOM provides the exact
// paragraph index. Returns 0 on failure.
int EditorGetParagraphNumber(HWND hEdit, int charIndex)
{
    IRichEditOle* pOle = NULL;
    ITextDocument* pTextDoc = NULL;
    ITextRange* pRange = NULL;
    long para = 0;

    if (hEdit == NULL || charIndex < 0)
        return 0;

    if (SendMessageW(hEdit, EM_GETOLEINTERFACE, 0, (LPARAM)&pOle) && pOle != NULL)
    {
        if (SUCCEEDED(pOle->QueryInterface(__uuidof(ITextDocument), (void**)&pTextDoc)) &&
            pTextDoc != NULL)
        {
            if (SUCCEEDED(pTextDoc->Range(charIndex, charIndex, &pRange)) && pRange != NULL)
            {
                pRange->GetIndex(tomParagraph, &para);
                pRange->Release();
            }
            pTextDoc->Release();
        }
        pOle->Release();
    }

    return (int)para;
}

// Position of the start of the paragraph that contains charIndex (0 on failure).
int EditorGetParagraphStart(HWND hEdit, int charIndex)
{
    IRichEditOle* pOle = NULL;
    ITextDocument* pTextDoc = NULL;
    ITextRange* pRange = NULL;
    long start = 0;
    long delta = 0;

    if (hEdit == NULL || charIndex < 0)
        return 0;

    if (SendMessageW(hEdit, EM_GETOLEINTERFACE, 0, (LPARAM)&pOle) && pOle != NULL)
    {
        if (SUCCEEDED(pOle->QueryInterface(__uuidof(ITextDocument), (void**)&pTextDoc)) &&
            pTextDoc != NULL)
        {
            if (SUCCEEDED(pTextDoc->Range(charIndex, charIndex, &pRange)) && pRange != NULL)
            {
                if (SUCCEEDED(pRange->StartOf(tomParagraph, 0, &delta)))
                    pRange->GetStart(&start);
                pRange->Release();
            }
            pTextDoc->Release();
        }
        pOle->Release();
    }

    return (int)start;
}

int EditorGetParagraphCount(HWND hEdit)
{
    GETTEXTLENGTHEX gtl = {};
    int length;
    int count;

    if (hEdit == NULL)
        return 1;

    gtl.flags = GTL_DEFAULT | GTL_NUMCHARS;
    gtl.codepage = 1200;
    length = (int)SendMessageW(hEdit, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
    if (length < 0)
        length = 0;

    count = EditorGetParagraphNumber(hEdit, length);
    return count > 0 ? count : 1;
}

int EditorGetParagraphStartByNumber(HWND hEdit, int lineNumber)
{
    IRichEditOle* pOle = NULL;
    ITextDocument* pTextDoc = NULL;
    ITextRange* pRange = NULL;
    long start = 0;
    long moved = 0;

    if (hEdit == NULL)
        return 0;
    if (lineNumber < 1)
        lineNumber = 1;

    if (SendMessageW(hEdit, EM_GETOLEINTERFACE, 0, (LPARAM)&pOle) && pOle != NULL)
    {
        if (SUCCEEDED(pOle->QueryInterface(__uuidof(ITextDocument), (void**)&pTextDoc)) &&
            pTextDoc != NULL)
        {
            if (SUCCEEDED(pTextDoc->Range(0, 0, &pRange)) && pRange != NULL)
            {
                if (SUCCEEDED(pRange->Move(tomParagraph, lineNumber - 1, &moved)))
                    pRange->GetStart(&start);
                pRange->Release();
            }
            pTextDoc->Release();
        }
        pOle->Release();
    }

    return (int)start;
}

void EditorSelectAll(void)
{
    if (g_hWndEdit == NULL)
        return;

    SendMessageW(g_hWndEdit, EM_SETSEL, 0, -1);
    SetFocus(g_hWndEdit);
}

void EditorPlaceCaretAtPoint(HWND hEdit, POINT pt)
{
    RECT rc;
    LRESULT position;

    if (hEdit == NULL)
        return;

    GetClientRect(hEdit, &rc);
    if (!PtInRect(&rc, pt))
        return;

    position = SendMessageW(hEdit, EM_CHARFROMPOS, 0, (LPARAM)&pt);
    if (position < 0)
        return;

    SendMessageW(hEdit, EM_SETSEL, position, position);
    SendMessageW(hEdit, EM_SCROLLCARET, 0, 0);
    InvalidateLineNumbers();
    UpdateStatusBar();
}

// When the window is reactivated with a click on the text, the first click also
// places the caret at the clicked point. Acts only while the left button is
// down and the point is inside the editor, so it does not move the caret on
// keyboard, menu, tab or status-bar activations.
void EditorPlaceCaretAtClick(HWND hEdit)
{
    POINT pt;

    if (hEdit == NULL)
        return;

    if ((GetKeyState(VK_LBUTTON) & 0x8000) == 0)
        return;

    if (!GetCursorPos(&pt))
        return;

    ScreenToClient(hEdit, &pt);
    EditorPlaceCaretAtPoint(hEdit, pt);
}

void EditorInsertTimeDate(void)
{
    SYSTEMTIME st;
    WCHAR szDate[128];
    WCHAR szTime[128];
    WCHAR szResult[256];

    if (g_hWndEdit == NULL)
        return;

    GetLocalTime(&st);
    GetTimeFormatW(LOCALE_USER_DEFAULT, TIME_NOSECONDS, &st, NULL,
                   szTime, ARRAYSIZE(szTime));
    GetDateFormatW(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &st, NULL,
                   szDate, ARRAYSIZE(szDate));

    StringCchPrintfW(szResult, ARRAYSIZE(szResult), L"%s %s", szTime, szDate);

    SendMessageW(g_hWndEdit, EM_REPLACESEL, TRUE, (LPARAM)szResult);
}

void EditorSetReadOnly(BOOL bReadOnly)
{
    if (g_hWndEdit != NULL)
        SendMessageW(g_hWndEdit, EM_SETREADONLY, bReadOnly, 0);
}

void EditorUpdateEncodingStatus(void)
{
    UpdateStatusBar();
}

// Asks what to do when "convert" and "reinterpret" would produce different
// results. Returns IDYES (convert), IDNO (reinterpret) or IDCANCEL.
static int AskEncodingChoice(TextEncoding target)
{
    WCHAR szFormat[512];
    WCHAR szMessage[1024];

    LoadStringResource(IDS_ENC_ASK, szFormat, ARRAYSIZE(szFormat));
    StringCchPrintfW(szMessage, ARRAYSIZE(szMessage), szFormat,
                     EncodingName(target), EncodingName(target));

    return MessageBoxW(g_hWndMain, szMessage, NOTBAD_NAME,
                       MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON1);
}

static BOOL ConfirmLossyEncoding(TextEncoding target)
{
    WCHAR szFormat[512];
    WCHAR szMessage[1024];

    LoadStringResource(IDS_ENC_LOSS, szFormat, ARRAYSIZE(szFormat));
    StringCchPrintfW(szMessage, ARRAYSIZE(szMessage), szFormat, EncodingName(target));

    return MessageBoxW(g_hWndMain, szMessage, NOTBAD_NAME,
                       MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) == IDOK;
}

// Replaces the document text while roughly preserving the selection and the
// scroll position. The document is marked modified (asterisk on the tab): what
// is on screen changed and has not been saved, and clearing the asterisk here
// would suggest the file was written. No undo history.
static void ReplaceTextAfterReinterpret(Document* pDoc, LPCWSTR lpNew)
{
    CHARRANGE cr = {};
    POINT scroll = {};

    SendMessageW(pDoc->hEdit, EM_EXGETSEL, 0, (LPARAM)&cr);
    SendMessageW(pDoc->hEdit, EM_GETSCROLLPOS, 0, (LPARAM)&scroll);

    EditorClearCurrentLineHighlight(pDoc);
    SetWindowTextW(pDoc->hEdit, lpNew);

    // Replacing the text may reset the RichEdit tab width.
    EditorApplyTabWidthTo(pDoc->hEdit);
    EditorUpdateHorizontalScrollBar(pDoc->hEdit);

    // The length may have changed; RichEdit clamps the selection to the end.
    SendMessageW(pDoc->hEdit, EM_EXSETSEL, 0, (LPARAM)&cr);
    SendMessageW(pDoc->hEdit, EM_SETSCROLLPOS, 0, (LPARAM)&scroll);

    SendMessageW(pDoc->hEdit, EM_SETMODIFY, TRUE, 0);
    SendMessageW(pDoc->hEdit, EM_EMPTYUNDOBUFFER, 0, 0);

    EditorUpdateCurrentLineHighlight(pDoc->hEdit);
    EditorRestartUniversalHighlight(pDoc, TRUE);
}

// Format > Encoding. Changes the active document encoding:
//  - Convert: the visible text does not change; only how it is written. The
//    document becomes modified, because the bytes on disk will differ.
//  - Reinterpret: the file bytes are read differently (the visible text
//    changes) and the document becomes modified. It is offered only for a file
//    with a path that has no edits or has already been reinterpreted since the
//    last save (so it can be reverted), and only when the result differs from
//    the current text; otherwise only Convert is available.
void EditorSetEncoding(TextEncoding encoding)
{
    Document* pDoc = g_pActiveDoc;
    LPWSTR lpText = NULL;
    LPWSTR lpNew = NULL;
    int length;
    BOOL bModified;
    BOOL bReinterpret = FALSE;

    if (pDoc == NULL || pDoc->hEdit == NULL || pDoc->encoding == encoding)
        return;

    bModified = (BOOL)SendMessageW(pDoc->hEdit, EM_GETMODIFY, 0, 0);
    length = GetWindowTextLengthW(pDoc->hEdit);

    if (length > 0)
    {
        lpText = (LPWSTR)LocalAlloc(LMEM_ZEROINIT, ((SIZE_T)length + 1) * sizeof(WCHAR));
        if (lpText == NULL)
            return;
        GetWindowTextW(pDoc->hEdit, lpText, length + 1);
    }

    if (lpText != NULL)
    {
        if (pDoc->bHasPath && (!bModified || pDoc->bReinterpreted) &&
            ReinterpretText(lpText, pDoc->encoding, encoding, &lpNew) &&
            lstrcmpW(lpText, lpNew) != 0)
        {
            int answer = AskEncodingChoice(encoding);

            if (answer != IDYES && answer != IDNO)
            {
                LocalFree(lpNew);
                LocalFree(lpText);
                return;
            }

            bReinterpret = (answer == IDNO);
        }

        // When converting, the current text must fit the new encoding.
        if (!bReinterpret && !CanEncodeLossless(lpText, encoding) &&
            !ConfirmLossyEncoding(encoding))
        {
            if (lpNew != NULL)
                LocalFree(lpNew);
            LocalFree(lpText);
            return;
        }
    }

    if (bReinterpret)
    {
        ReplaceTextAfterReinterpret(pDoc, lpNew);
        pDoc->bReinterpreted = TRUE;
    }
    else if (length > 0 || pDoc->bHasPath)
    {
        // A new empty document does not become "dirty" just by changing encoding.
        SendMessageW(pDoc->hEdit, EM_SETMODIFY, TRUE, 0);
    }

    pDoc->encoding = encoding;

    if (lpNew != NULL)
        LocalFree(lpNew);
    if (lpText != NULL)
        LocalFree(lpText);

    DocUpdateTabTitle(pDoc);
    InvalidateLineNumbers();
    UpdateWindowTitle();
    UpdateStatusBar();
    UpdateEditMenuState(g_hWndMain);
}

// Batch operations: no notifications (EN_CHANGE/EN_SELCHANGE per line) and no
// intermediate repaint, to avoid flicker and slowdowns.
DWORD EditorBeginBatch(HWND hEdit)
{
    DWORD oldMask = (DWORD)SendMessageW(hEdit, EM_SETEVENTMASK, 0, 0);

    SendMessageW(hEdit, WM_SETREDRAW, FALSE, 0);
    return oldMask;
}

void EditorEndBatch(HWND hEdit, DWORD oldMask)
{
    SendMessageW(hEdit, EM_SETEVENTMASK, 0, (LPARAM)oldMask);
    SendMessageW(hEdit, WM_SETREDRAW, TRUE, 0);
    RedrawWindow(hEdit, NULL, NULL, RDW_INVALIDATE | RDW_FRAME);
}

// Cut/paste replaces several paragraphs at once; the per-paragraph highlight
// driven by EN_CHANGE does not cover the whole block. Redo the visible range
// after the edit so pasted text does not stay without bold/italic.
static void EditorRefreshAfterClipboardEdit(HWND hEdit)
{
    Document* pDoc = DocFromEdit(hEdit);

    if (pDoc == NULL)
        return;

    EditorRestartUniversalHighlight(pDoc, FALSE);
    EditorProcessViewportHighlight();
}

BOOL EditorCopyToClipboard(HWND hEdit, BOOL bCut)
{
    int start;
    int end;
    int copied;
    int i;
    LPWSTR lpText;
    std::wstring clip;
    HGLOBAL hMem;
    LPWSTR lpDst;
    BOOL clipboardOk = FALSE;
    CHARRANGE cr;

    if (hEdit == NULL)
        return TRUE;

    if (bCut && (GetWindowLongPtrW(hEdit, GWL_STYLE) & ES_READONLY))
        return TRUE;

    GetEditSelection(hEdit, &start, &end);
    if (start < 0)
        start = 0;
    if (end < start)
        end = start;
    if (start == end)
        return TRUE;

    lpText = (LPWSTR)LocalAlloc(LMEM_ZEROINIT,
                                ((SIZE_T)(end - start) + 1) * sizeof(WCHAR));
    if (lpText == NULL)
        return TRUE;

    {
        TEXTRANGEW tr = {};

        tr.chrg.cpMin = start;
        tr.chrg.cpMax = end;
        tr.lpstrText = lpText;
        copied = (int)SendMessageW(hEdit, EM_GETTEXTRANGE, 0, (LPARAM)&tr);
    }
    if (copied < 0)
        copied = 0;
    if (copied > end - start)
        copied = end - start;
    lpText[copied] = L'\0';

    clip.reserve((size_t)copied + 16);
    for (i = 0; i < copied; ++i)
    {
        WCHAR ch = lpText[i];

        if (ch == L'\r')
        {
            if (i + 1 < copied && lpText[i + 1] == L'\n')
                ++i;
            clip.append(L"\r\n");
        }
        else if (ch == L'\n')
        {
            clip.append(L"\r\n");
        }
        else
        {
            clip.push_back(ch);
        }
    }
    LocalFree(lpText);

    if (!clip.empty())
    {
        hMem = GlobalAlloc(GMEM_MOVEABLE, (clip.size() + 1) * sizeof(WCHAR));
        if (hMem != NULL)
        {
            lpDst = (LPWSTR)GlobalLock(hMem);
            if (lpDst != NULL)
            {
                memcpy(lpDst, clip.c_str(), (clip.size() + 1) * sizeof(WCHAR));
                GlobalUnlock(hMem);

                if (OpenClipboard(hEdit))
                {
                    if (EmptyClipboard() &&
                        SetClipboardData(CF_UNICODETEXT, hMem) != NULL)
                    {
                        hMem = NULL;
                        clipboardOk = TRUE;
                    }
                    CloseClipboard();
                }
            }
            if (hMem != NULL)
                GlobalFree(hMem);
        }
    }

    if (bCut && clipboardOk)
    {
        cr.cpMin = start;
        cr.cpMax = end;
        SendMessageW(hEdit, EM_EXSETSEL, 0, (LPARAM)&cr);
        SendMessageW(hEdit, EM_REPLACESEL, TRUE, (LPARAM)L"");
        EditorRefreshAfterClipboardEdit(hEdit);
    }

    return TRUE;
}

BOOL EditorPasteFromClipboard(HWND hEdit)
{
    HANDLE hData;
    std::wstring text;
    std::wstring normalized;
    size_t i;

    if (hEdit == NULL)
        return TRUE;

    if (GetWindowLongPtrW(hEdit, GWL_STYLE) & ES_READONLY)
        return TRUE;

    if (!OpenClipboard(hEdit))
        return TRUE;

    hData = GetClipboardData(CF_UNICODETEXT);
    if (hData != NULL)
    {
        LPWSTR lpData = (LPWSTR)GlobalLock(hData);

        if (lpData != NULL)
        {
            text.assign(lpData);
            GlobalUnlock(hData);
        }
    }
    else
    {
        hData = GetClipboardData(CF_TEXT);
        if (hData != NULL)
        {
            char* lpData = (char*)GlobalLock(hData);

            if (lpData != NULL)
            {
                int cch = MultiByteToWideChar(CP_ACP, 0, lpData, -1, NULL, 0);

                if (cch > 0)
                {
                    std::vector<WCHAR> buffer((size_t)cch);

                    MultiByteToWideChar(CP_ACP, 0, lpData, -1, &buffer[0], cch);
                    text.assign(&buffer[0]);
                }
                GlobalUnlock(hData);
            }
        }
    }

    CloseClipboard();

    if (text.empty())
        return TRUE;

    normalized.reserve(text.size());
    for (i = 0; i < text.size(); ++i)
    {
        WCHAR ch = text[i];

        if (ch == L'\r')
        {
            if (i + 1 < text.size() && text[i + 1] == L'\n')
                ++i;
            normalized.push_back(L'\r');
        }
        else if (ch == L'\n')
        {
            normalized.push_back(L'\r');
        }
        else
        {
            normalized.push_back(ch);
        }
    }

    EditorResetTypingFormatForPaste(hEdit);
    SendMessageW(hEdit, EM_REPLACESEL, TRUE, (LPARAM)normalized.c_str());
    EditorRefreshAfterClipboardEdit(hEdit);
    return TRUE;
}

void EditorConvertTabs(BOOL bTabsToSpaces)
{
    int length;
    int tabWidth;
    int i;
    int o = 0;
    LPWSTR lpSrc;
    LPWSTR lpDst;
    SIZE_T capacity;
    int selStart;
    int selEnd;

    if (g_hWndEdit == NULL)
        return;

    {
        // Character count, with line breaks as RichEdit stores them (CR),
        // matching what EM_GETTEXTEX returns below.
        GETTEXTLENGTHEX gtl = {};
        gtl.flags = GTL_DEFAULT | GTL_NUMCHARS;
        gtl.codepage = 1200;    // CP_UTF16
        length = (int)SendMessageW(g_hWndEdit, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
    }
    if (length <= 0)
        return;

    tabWidth = GetTabWidth();
    capacity = (SIZE_T)length + 1;
    if (bTabsToSpaces)
    {
        if ((SIZE_T)length > (SIZE_T)(-1) / (SIZE_T)tabWidth)
            return;
        capacity = (SIZE_T)length * (SIZE_T)tabWidth + 1;
    }

    lpSrc = (LPWSTR)LocalAlloc(LMEM_FIXED, ((SIZE_T)length + 1) * sizeof(WCHAR));
    if (lpSrc == NULL)
        return;

    lpDst = (LPWSTR)LocalAlloc(LMEM_FIXED, capacity * sizeof(WCHAR));
    if (lpDst == NULL)
    {
        LocalFree(lpSrc);
        return;
    }

    {
        GETTEXTEX gt = {};
        gt.cb = (DWORD)(((SIZE_T)length + 1) * sizeof(WCHAR));
        gt.flags = GT_DEFAULT;
        gt.codepage = 1200;     // CP_UTF16
        length = (int)SendMessageW(g_hWndEdit, EM_GETTEXTEX, (WPARAM)&gt, (LPARAM)lpSrc);
        lpSrc[length] = L'\0';
    }

    i = 0;
    while (i < length)
    {
        int indentEnd = i;

        while (indentEnd < length &&
               (lpSrc[indentEnd] == L' ' || lpSrc[indentEnd] == L'\t'))
        {
            ++indentEnd;
        }

        if (bTabsToSpaces)
        {
            int k;
            for (k = i; k < indentEnd; ++k)
            {
                if (lpSrc[k] == L'\t')
                {
                    int s;
                    for (s = 0; s < tabWidth; ++s)
                        lpDst[o++] = L' ';
                }
                else
                {
                    lpDst[o++] = lpSrc[k];
                }
            }
        }
        else
        {
            int k = i;
            while (k < indentEnd)
            {
                if (lpSrc[k] == L'\t')
                {
                    lpDst[o++] = L'\t';
                    ++k;
                }
                else
                {
                    int run = 0;
                    int tabs;
                    int rem;
                    int s;
                    while (k + run < indentEnd && lpSrc[k + run] == L' ')
                        ++run;
                    tabs = run / tabWidth;
                    rem = run % tabWidth;
                    for (s = 0; s < tabs; ++s)
                        lpDst[o++] = L'\t';
                    for (s = 0; s < rem; ++s)
                        lpDst[o++] = L' ';
                    k += run;
                }
            }
        }

        i = indentEnd;

        while (i < length && lpSrc[i] != L'\r' && lpSrc[i] != L'\n')
            lpDst[o++] = lpSrc[i++];

        if (i < length && lpSrc[i] == L'\r')
        {
            lpDst[o++] = lpSrc[i++];
            if (i < length && lpSrc[i] == L'\n')
                lpDst[o++] = lpSrc[i++];
        }
        else if (i < length && lpSrc[i] == L'\n')
        {
            lpDst[o++] = lpSrc[i++];
        }
    }

    lpDst[o] = L'\0';

    // Nothing to convert: do not replace the text (avoids a pointless
    // undo/modified state) and tell the user, so they know the command ran.
    if (o == length && memcmp(lpSrc, lpDst, (size_t)o * sizeof(WCHAR)) == 0)
    {
        WCHAR szNothing[256];

        LocalFree(lpSrc);
        LocalFree(lpDst);

        LoadStringResource(bTabsToSpaces ? IDS_INDENT_NO_TABS : IDS_INDENT_NO_SPACES,
                           szNothing, ARRAYSIZE(szNothing));
        MessageBoxW(g_hWndMain, szNothing, NOTBAD_NAME, MB_OK | MB_ICONINFORMATION);
        return;
    }

    GetEditSelection(g_hWndEdit, &selStart, &selEnd);

    // Single replacement, with no notifications or intermediate repaint, while
    // keeping the scroll position (one undo step and no flicker).
    int firstVisible = (int)SendMessageW(g_hWndEdit, EM_GETFIRSTVISIBLELINE, 0, 0);
    DWORD oldMask = EditorBeginBatch(g_hWndEdit);

    SendMessageW(g_hWndEdit, EM_SETSEL, 0, -1);
    // EM_REPLACESEL inherits the character format at the start of the selection.
    // With the line highlight on and the caret on the first line, the new text
    // inherited the NOTBAD_HIGHLIGHT_COLOR background and painted the whole
    // document. Neutralize the format first.
    EditorResetTypingFormatForPaste(g_hWndEdit);
    SendMessageW(g_hWndEdit, EM_REPLACESEL, TRUE, (LPARAM)lpDst);

    int newStart = selStart;
    int newEnd = selEnd;
    if (newStart > o)
        newStart = o;
    if (newEnd > o)
        newEnd = o;
    SendMessageW(g_hWndEdit, EM_SETSEL, newStart, newEnd);

    {
        int nowVisible = (int)SendMessageW(g_hWndEdit, EM_GETFIRSTVISIBLELINE, 0, 0);
        if (nowVisible != firstVisible)
            SendMessageW(g_hWndEdit, EM_LINESCROLL, 0, firstVisible - nowVisible);
    }

    EditorEndBatch(g_hWndEdit, oldMask);

    // Same case as block Tab: the batch replacement does not notify EN_CHANGE.
    {
        Document* pDoc = DocFromEdit(g_hWndEdit);

        if (pDoc != NULL)
        {
            EditorRestartUniversalHighlight(pDoc, FALSE);
            EditorUpdateCurrentLineHighlight(g_hWndEdit);
            EditorProcessViewportHighlight();
        }
    }

    LocalFree(lpSrc);
    LocalFree(lpDst);

    if (g_pActiveDoc != NULL)
        DocUpdateTabTitle(g_pActiveDoc);
    UpdateWindowTitle();
    UpdateStatusBar();
    UpdateEditMenuState(g_hWndMain);
    InvalidateLineNumbers();
}
