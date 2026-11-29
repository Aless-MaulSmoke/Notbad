#include "window_nb.h"
#include "editor_nb.h"

#include <richedit.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shlguid.h>
#include <shobjidl.h>
#include <wininet.h>
#include <algorithm>
#include <string>
#include <vector>

// ===========================================================================
// Line-number gutter (separate NotbadLineNumbers window).
// ===========================================================================

#define LINE_NUMBER_SCROLL_TIMER   0x4C4E
#define LINE_NUMBER_SCROLL_POLL_MS 30

static int g_lineNumberScrollY = 0;
static HFONT g_hFontBlock = NULL;

static void ResetLineNumberBlockFont(void)
{
    if (g_hFontBlock != NULL)
    {
        DeleteObject(g_hFontBlock);
        g_hFontBlock = NULL;
    }
}

static HFONT EnsureLineNumberBlockFont(void)
{
    LOGFONTW lf = {};

    if (g_hFontBlock != NULL)
        return g_hFontBlock;

    if (g_hFont == NULL)
        return NULL;

    if (GetObjectW(g_hFont, sizeof(lf), &lf) != sizeof(lf))
        return NULL;

    lf.lfWeight = FW_BOLD;
    g_hFontBlock = CreateFontIndirectW(&lf);
    return g_hFontBlock;
}

// RichEdit scrolls smoothly (mouse wheel, auto-scroll while typing, Page Down
// etc.): the position only changes some time after the event. A short timer
// continuously compares the vertical scroll position and repaints the gutter
// during the animation, without depending on the exact moment each
// message/notification arrives. EM_GETSCROLLPOS is in pixels and detects both
// the partial and the whole-line displacement.
static int GetEditScrollY(HWND hEdit)
{
    POINT pt = { 0, 0 };

    if (hEdit == NULL)
        return 0;

    SendMessageW(hEdit, EM_GETSCROLLPOS, 0, (LPARAM)&pt);
    return (int)pt.y;
}

int NbLineNumbersWidth(void)
{
    int lines = 1;
    int digits = 1;
    HDC hdc;
    HGDIOBJ oldFont;
    WCHAR szSample[16];
    SIZE size = {};
    int width;
    int i;

    if (g_hWndEdit != NULL)
    {
        // Counts paragraphs, not physical lines: with word wrap the physical total
        // can be much larger and would widen the gutter unnecessarily.
        lines = EditorGetParagraphCount(g_hWndEdit);
    }
    if (lines < 1)
        lines = 1;

    while (lines >= 10)
    {
        lines /= 10;
        ++digits;
    }
    if (digits < 2)
        digits = 2;

    hdc = GetDC(g_hWndMain);
    if (hdc == NULL)
        return 40;

    oldFont = SelectObject(hdc, g_hFont != NULL ? (HGDIOBJ)g_hFont
                                                : GetStockObject(SYSTEM_FIXED_FONT));

    for (i = 0; i < digits; ++i)
        szSample[i] = L'9';
    szSample[digits] = L'\0';
    GetTextExtentPoint32W(hdc, szSample, digits, &size);

    SelectObject(hdc, oldFont);
    ReleaseDC(g_hWndMain, hdc);

    width = size.cx + 12;
    if (width < 32)
        width = 32;
    return width;
}

// Repainting the gutter on every key is unnecessary: the numbers only change
// when the number of RichEdit lines changes (line break/insertion).
void NbLineNumbersOnEdit(HWND hEdit)
{
    static HWND s_hLastEdit = NULL;
    static int  s_lastCount = -1;
    int count;

    if (hEdit == NULL)
        return;

    count = (int)SendMessageW(hEdit, EM_GETLINECOUNT, 0, 0);
    if (hEdit != s_hLastEdit || count != s_lastCount)
    {
        s_hLastEdit = hEdit;
        s_lastCount = count;
        InvalidateLineNumbers();
    }
}

LRESULT CALLBACK LineNumbersWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hWnd, &ps);
        RECT rc;
        HDC hdcMem;
        HBITMAP hbmMem;
        HGDIOBJ oldMemBitmap;

        GetClientRect(hWnd, &rc);

        // Double buffering: the gutter repaints on every scroll and the flicker of
        // the RichEdit beside it is very visible without this.
        hdcMem = CreateCompatibleDC(hdc);
        hbmMem = hdcMem != NULL ? CreateCompatibleBitmap(hdc, rc.right, rc.bottom) : NULL;
        if (hdcMem == NULL || hbmMem == NULL)
        {
            if (hbmMem != NULL)
                DeleteObject(hbmMem);
            if (hdcMem != NULL)
                DeleteDC(hdcMem);
            hdcMem = hdc;
            oldMemBitmap = NULL;
        }
        else
        {
            oldMemBitmap = SelectObject(hdcMem, hbmMem);
        }

        FillRect(hdcMem, &rc, (HBRUSH)(COLOR_BTNFACE + 1));

        if (g_hWndEdit != NULL)
        {
            HGDIOBJ hNormalFont = g_hFont != NULL ? (HGDIOBJ)g_hFont
                                                  : GetStockObject(SYSTEM_FIXED_FONT);
            HFONT hBlockFont = EnsureLineNumberBlockFont();
            HGDIOBJ oldFont = SelectObject(hdcMem, hNormalFont);
            TEXTMETRICW tm;
            RECT rcEdit;
            int lineHeight;
            int lineCount;
            int firstLine = 0;
            int start;
            int line;
            int logical = 0;
            int zoomNum = 0;
            int zoomDen = 0;

            SetBkMode(hdcMem, TRANSPARENT);
            SetTextColor(hdcMem, GetSysColor(COLOR_GRAYTEXT));

            GetTextMetricsW(hdcMem, &tm);
            lineHeight = tm.tmHeight + tm.tmExternalLeading;
            if (lineHeight <= 0)
                lineHeight = 16;

            SendMessageW(g_hWndEdit, EM_GETRECT, 0, (LPARAM)&rcEdit);

            // Content zoom: the height of each text line follows the zoom, but the
            // gutter font does not. The real line height is used below to center the
            // number vertically.
            SendMessageW(g_hWndEdit, EM_GETZOOM, (WPARAM)&zoomNum, (LPARAM)&zoomDen);
            if (zoomNum <= 0 || zoomDen <= 0)
            {
                zoomNum = 1;
                zoomDen = 1;
            }

            // RichEdit: the EM_CHARFROMPOS lParam is a pointer to POINTL
            // (MAKELPARAM, as in Edit, becomes an invalid pointer and causes an AV).
            POINTL ptTop;
            ptTop.x = rcEdit.left;
            ptTop.y = rcEdit.top + 1;
            LRESULT charIndex = SendMessageW(g_hWndEdit, EM_CHARFROMPOS, 0, (LPARAM)&ptTop);

            // RichEdit has a border (WS_EX_CLIENTEDGE): converts its client Y
            // to the gutter client Y.
            POINT origin = { 0, 0 };
            ClientToScreen(g_hWndEdit, &origin);
            ScreenToClient(hWnd, &origin);
            if ((int)charIndex >= 0)
                firstLine = (int)SendMessageW(g_hWndEdit, EM_LINEFROMCHAR, charIndex, 0);
            if (firstLine < 0)
                firstLine = 0;

            lineCount = (int)SendMessageW(g_hWndEdit, EM_GETLINECOUNT, 0, 0);
            start = firstLine > 1 ? firstLine - 1 : 0;

            // The number of each logical line is centered vertically in its whole
            // block (all word-wrap visual lines), not only in the first. Each number
            // is painted when the block ends, that is, upon reaching the start of the
            // next logical line (or the end of the area). If part of the block is off
            // screen, center it in the visible part so the number does not disappear
            // while the line is on screen.
            int pendingLogical = 0;
            int pendingTop = 0;
            int endBottom = 0;
            const int fallbackRow = MulDiv(lineHeight, zoomNum, zoomDen);

            auto flushNumber = [&](int blockBottom)
            {
                WCHAR szNumber[32];
                RECT rcNumber;
                int top = pendingTop;
                int bottom = blockBottom;

                if (pendingLogical <= 0)
                    return;

                if (bottom > 0 && top < rc.bottom)
                {
                    if (top < 0)
                        top = 0;
                    if (bottom > rc.bottom)
                        bottom = rc.bottom;

                    StringCchPrintfW(szNumber, ARRAYSIZE(szNumber), L"%d", pendingLogical);
                    rcNumber.left = rc.left;
                    rcNumber.top = top;
                    rcNumber.right = rc.right - 5;
                    rcNumber.bottom = bottom;

                    if (g_settings.autoIndent &&
                        g_pActiveDoc != NULL &&
                        g_pActiveDoc->hEdit == g_hWndEdit &&
                        NbDoc(g_pActiveDoc)->bIndentBlockValid &&
                        pendingLogical >= NbDoc(g_pActiveDoc)->indentBlockFirst &&
                        pendingLogical <= NbDoc(g_pActiveDoc)->indentBlockLast)
                    {
                        if (hBlockFont != NULL)
                            SelectObject(hdcMem, hBlockFont);
                        SetTextColor(hdcMem, GetSysColor(COLOR_WINDOWTEXT));
                    }
                    else
                    {
                        SelectObject(hdcMem, hNormalFont);
                        SetTextColor(hdcMem, GetSysColor(COLOR_GRAYTEXT));
                    }

                    DrawTextW(hdcMem, szNumber, -1, &rcNumber,
                              DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
                }

                pendingLogical = 0;
            };

            for (line = start; line < lineCount; ++line)
            {
                int index = (int)SendMessageW(g_hWndEdit, EM_LINEINDEX, line, 0);
                int y;
                BOOL isContinuation = FALSE;

                if (index < 0)
                    break;

                // Word-wrap continuation: the previous character is not a line
                // break; the visual line does not get its own number.
                if (index > 0)
                {
                    TEXTRANGEW tr = {};
                    WCHAR szPrev[2] = {};
                    tr.chrg.cpMin = index - 1;
                    tr.chrg.cpMax = index;
                    tr.lpstrText = szPrev;
                    if (SendMessageW(g_hWndEdit, EM_GETTEXTRANGE, 0, (LPARAM)&tr) &&
                        szPrev[0] != L'\r' && szPrev[0] != L'\n')
                    {
                        isContinuation = TRUE;
                    }
                }

                if (line == start)
                {
                    logical = EditorGetParagraphNumber(g_hWndEdit, index);
                    if (logical <= 0)
                        logical = line + 1;
                }
                else if (!isContinuation)
                {
                    ++logical;
                }

                POINTL ptLine = { 0, 0 };

                // RichEdit: wParam = output POINTL*, lParam = character index.
                SendMessageW(g_hWndEdit, EM_POSFROMCHAR, (WPARAM)&ptLine, (LPARAM)index);

                y = (int)ptLine.y + (int)origin.y;
                if (y > rc.bottom)
                {
                    endBottom = y;
                    break;
                }
                endBottom = y + fallbackRow;

                if (!isContinuation)
                {
                    // Start of a new logical line: closes the previous block.
                    flushNumber(y);
                    pendingLogical = logical;
                    pendingTop = y;
                }
                else if (line == start)
                {
                    // First visual line of the area and a continuation of a logical
                    // line that started above: the visible block starts here.
                    pendingLogical = logical;
                    pendingTop = y;
                }
            }

            flushNumber(endBottom);

            SelectObject(hdcMem, oldFont);
        }

        HPEN pen = CreatePen(PS_SOLID, 1, GetSysColor(COLOR_3DSHADOW));
        if (pen != NULL)
        {
            HGDIOBJ oldPen = SelectObject(hdcMem, pen);
            MoveToEx(hdcMem, rc.right - 1, 0, NULL);
            LineTo(hdcMem, rc.right - 1, rc.bottom);
            SelectObject(hdcMem, oldPen);
            DeleteObject(pen);
        }

        if (hdcMem != hdc)
        {
            BitBlt(hdc, 0, 0, rc.right, rc.bottom, hdcMem, 0, 0, SRCCOPY);
            SelectObject(hdcMem, oldMemBitmap);
            DeleteObject(hbmMem);
            DeleteDC(hdcMem);
        }

        EndPaint(hWnd, &ps);
        return 0;
    }

    case WM_TIMER:
        if (wParam == LINE_NUMBER_SCROLL_TIMER)
        {
            int scrollY = GetEditScrollY(g_hWndEdit);

            if (scrollY != g_lineNumberScrollY)
            {
                g_lineNumberScrollY = scrollY;
                InvalidateRect(hWnd, NULL, FALSE);
            }
            return 0;
        }
        break;

    case WM_SETFONT:
        ResetLineNumberBlockFont();
        InvalidateRect(hWnd, NULL, TRUE);
        return 0;

    default:
        break;
    }

    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

static void StartLineNumbersScrollTimer(void)
{
    if (g_hWndLineNumbers == NULL || !IsWindow(g_hWndLineNumbers))
        return;
    if (!g_settings.showLineNumbers)
        return;

    g_lineNumberScrollY = GetEditScrollY(g_hWndEdit);
    SetTimer(g_hWndLineNumbers, LINE_NUMBER_SCROLL_TIMER,
             LINE_NUMBER_SCROLL_POLL_MS, NULL);
}

void NbLineNumbersCreate(HWND hWnd)
{
    g_hWndLineNumbers = CreateWindowExW(0, NOTBAD_LINENUMBERS_CLASS, NULL,
                                        WS_CHILD | WS_CLIPSIBLINGS,
                                        0, 0, 0, 0,
                                        hWnd, NULL, g_hInstance, NULL);
    if (g_hWndLineNumbers == NULL)
        return;

    if (g_hFont != NULL)
        SendMessageW(g_hWndLineNumbers, WM_SETFONT, (WPARAM)g_hFont, TRUE);

    ShowWindow(g_hWndLineNumbers, g_settings.showLineNumbers ? SW_SHOW : SW_HIDE);
    if (g_settings.showLineNumbers)
        StartLineNumbersScrollTimer();
}

void InvalidateLineNumbers(void)
{
    if (g_hWndLineNumbers == NULL || !IsWindow(g_hWndLineNumbers))
        return;
    if (!g_settings.showLineNumbers)
        return;

    RECT rc;
    GetWindowRect(g_hWndLineNumbers, &rc);
    if ((rc.right - rc.left) != NbLineNumbersWidth())
        LayoutMainWindow();

    InvalidateRect(g_hWndLineNumbers, NULL, FALSE);
}

void NbLineNumbersToggle(void)
{
    g_settings.showLineNumbers = !g_settings.showLineNumbers;
    if (g_hWndLineNumbers != NULL)
    {
        ShowWindow(g_hWndLineNumbers, g_settings.showLineNumbers ? SW_SHOW : SW_HIDE);
        if (g_settings.showLineNumbers)
            StartLineNumbersScrollTimer();
        else
            KillTimer(g_hWndLineNumbers, LINE_NUMBER_SCROLL_TIMER);
    }

    LayoutMainWindow();
    InvalidateLineNumbers();
    UpdateEditMenuState(g_hWndMain);
    SettingsSave();
}

void NbLineNumbersCleanup(void)
{
    g_hWndLineNumbers = NULL;
    ResetLineNumberBlockFont();
}

// ===========================================================================
// Notbad message routing / timers on the main window.
// Covers the Overwrite caret (timer/poll), the ReapplyCaret message, the
// highlight WM_TIMER and routing of EN_CHANGE / EN_VSCROLL / EN_SELCHANGE.
// ===========================================================================

// ---------------------------------------------------------------------------
// Overwrite-mode caret. RichEdit recreates its own caret when scrolling (bar,
// wheel) and when the zoom changes without notifying, and the block went back to
// the thin bar even with the document still in Overwrite. A short timer compares
// scroll position and zoom and reapplies the caret shape when something changes.
// ---------------------------------------------------------------------------
#define CARET_SHAPE_TIMER      0x4E43
#define CARET_SHAPE_POLL_MS    40

static HWND  s_hCaretWatchEdit = NULL;
static POINT s_caretWatchScroll = { -1, -1 };
static int   s_caretWatchZoomNum = -1;
static int   s_caretWatchZoomDen = -1;
static int   s_caretWatchSelStart = -1;
static int   s_caretWatchSelEnd = -1;

// Message posted by EN_SELCHANGE: RichEdit recreates its own caret AFTER
// notifying the selection change (mouse click, arrows), so the Overwrite shape
// must be reapplied when its handling has finished.
static UINT GetReapplyCaretMessage(void)
{
    static UINT s_msg = 0;

    if (s_msg == 0)
        s_msg = RegisterWindowMessageW(L"Notbad.ReapplyCaret");
    return s_msg;
}

static void CheckOverwriteCaretShape(void)
{
    Document* pDoc;
    POINT scroll = { 0, 0 };
    int zoomNum = 0;
    int zoomDen = 0;
    int selStart = 0;
    int selEnd = 0;

    if (g_hWndEdit == NULL || !IsWindow(g_hWndEdit) || GetFocus() != g_hWndEdit)
    {
        s_hCaretWatchEdit = NULL;
        return;
    }

    pDoc = DocFromEdit(g_hWndEdit);
    if (pDoc == NULL || !NbDoc(pDoc)->bOverwrite)
    {
        s_hCaretWatchEdit = NULL;
        return;
    }

    SendMessageW(g_hWndEdit, EM_GETSCROLLPOS, 0, (LPARAM)&scroll);
    SendMessageW(g_hWndEdit, EM_GETZOOM, (WPARAM)&zoomNum, (LPARAM)&zoomDen);
    SendMessageW(g_hWndEdit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);

    if (s_hCaretWatchEdit == g_hWndEdit &&
        scroll.x == s_caretWatchScroll.x && scroll.y == s_caretWatchScroll.y &&
        zoomNum == s_caretWatchZoomNum && zoomDen == s_caretWatchZoomDen &&
        selStart == s_caretWatchSelStart && selEnd == s_caretWatchSelEnd)
    {
        return;
    }

    s_hCaretWatchEdit = g_hWndEdit;
    s_caretWatchScroll = scroll;
    s_caretWatchZoomNum = zoomNum;
    s_caretWatchZoomDen = zoomDen;
    s_caretWatchSelStart = selStart;
    s_caretWatchSelEnd = selEnd;

    EditorUpdateCaretShape(g_hWndEdit);
}

void NbInit(HWND hWnd)
{
    SetTimer(hWnd, CARET_SHAPE_TIMER, CARET_SHAPE_POLL_MS, NULL);
}

void NbShutdown(HWND hWnd)
{
    KillTimer(hWnd, CARET_SHAPE_TIMER);
    KillTimer(hWnd, NOTBAD_CODE_HIGHLIGHT_TIMER);
}

void NbOnSize(void)
{
    if (g_pActiveDoc != NULL)
    {
        NbDoc(g_pActiveDoc)->bCodeHighlightViewValid = FALSE;
        EditorScheduleUniversalHighlight(g_pActiveDoc);
    }
}

// ===========================================================================
// File Tree - drag/drop and window handlers. The item drag state lives here;
// window.cpp only calls NbHandleMessage / HandleTreeAccelerator.
// ===========================================================================
static BOOL         g_bTreeItemDrag = FALSE;
static HTREEITEM    g_bTreeDragDropItem = NULL;
static HIMAGELIST   g_hTreeDragImage = NULL;
static std::wstring g_treeItemDragSrc;

static UINT GetLabelSelectBaseMessage(void);
static void TreeItemDragEnd(void);
static BOOL TreeDropTargetIsValid(HTREEITEM hTarget, LPCWSTR lpSrcPath, BOOL bMove);
static BOOL NbHandleTreeNotify(HWND hWnd, NMHDR* hdr, LPARAM lParam, LRESULT* pResult);
static BOOL NbHandleTreeCommand(HWND hWnd, UINT id);
static BOOL NbHandleTabCommand(UINT id);
static BOOL NbHandleFeatureCommand(HWND hWnd, UINT id);

BOOL NbHandleMessage(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* pResult)
{
    if (msg == GetReapplyCaretMessage())
    {
        HWND hEdit = (HWND)lParam;

        if (hEdit != NULL && IsWindow(hEdit))
            EditorUpdateCaretShape(hEdit);
        *pResult = 0;
        return TRUE;
    }

    // Tree rebuild deferred by TVN_ENDLABELEDITW: the TreeView has already
    // finished the notification when this is processed.
    if (msg == GetTreeRenameDoneMessage())
    {
        WCHAR* pszNewPath = (WCHAR*)lParam;

        RefreshFileTree();

        if (pszNewPath != NULL)
        {
            TreeSelectItemByPath(pszNewPath);
            delete[] pszNewPath;
        }
        TreeRestoreFocus();
        *pResult = 0;
        return TRUE;
    }

    // Reapplies the base-name selection after the TreeView stabilizes the label
    // edit control.
    if (msg == GetLabelSelectBaseMessage())
    {
        HWND hEdit = NULL;

        if (g_hWndTree != NULL)
            hEdit = TreeView_GetEditControl(g_hWndTree);

        if (hEdit != NULL)
        {
            WCHAR szText[MAX_PATH] = {};

            GetWindowTextW(hEdit, szText, ARRAYSIZE(szText));

            int len = lstrlenW(szText);
            int selEnd = len;

            HTREEITEM hItem = TreeView_GetSelection(g_hWndTree);
            WCHAR* pszPath = (hItem != NULL) ? GetTreeItemPath(hItem) : NULL;
            BOOL isDir = (pszPath != NULL && PathIsDirectoryW(pszPath));

            if (!isDir)
            {
                LPCWSTR lpExt = PathFindExtensionW(szText);

                if (lpExt != NULL && lpExt[0] != L'\0' && lpExt != szText)
                {
                    int extLen = lstrlenW(lpExt);

                    if (extLen < len)
                        selEnd = len - extLen;
                }
            }

            SendMessageW(hEdit, EM_SETSEL, 0, (LPARAM)selEnd);
        }
        *pResult = 0;
        return TRUE;
    }

    // The user put something new in the global Clipboard: if there was a cut
    // (translucent) item pending in the tree, the state returns to normal.
    if (msg == WM_CLIPBOARDUPDATE)
    {
        if (g_treeCutPending)
            TreeClearClipboardMark();
        *pResult = 0;
        return TRUE;
    }

    // Tab close button (posted by TabsSubclassProc).
    if (msg == WM_NOTBAD_CLOSETAB)
    {
        int index = (int)wParam;

        NbTabsClearHot();
        if (index >= 0 && index < (int)g_documents.size())
            DocClose(g_documents[index]);
        *pResult = 0;
        return TRUE;
    }

    // New version detected by the check thread (StartVersionCheck).
    if (msg == WM_NOTBAD_NEWVERSION)
    {
        LPWSTR lpRemote = (LPWSTR)lParam;

        if (lpRemote != NULL)
        {
            WCHAR szFormat[512];
            WCHAR szMessage[640];

            LoadStringResource(IDS_NEW_VERSION, szFormat, ARRAYSIZE(szFormat));
            StringCchPrintfW(szMessage, ARRAYSIZE(szMessage), szFormat,
                             lpRemote, NOTBAD_VERSION);

            if (MessageBoxW(hWnd, szMessage, NOTBAD_NAME,
                            MB_ICONINFORMATION | MB_YESNO) == IDYES)
            {
                ShellExecuteW(hWnd, L"open", NOTBAD_RELEASES_URL,
                              NULL, NULL, SW_SHOWNORMAL);
            }

            LocalFree(lpRemote);
        }
        *pResult = 0;
        return TRUE;
    }

    // Files/folders dragged onto the window (Notbad: always in a new tab).
    if (msg == WM_DROPFILES)
    {
        HDROP hDrop = (HDROP)wParam;
        UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, NULL, 0);
        WCHAR szFile[MAX_FILE_PATH];
        DWORD attrs;
        UINT i;

        // A single dragged folder opens the File Tree exactly at it. With more
        // than one item in the drag, this shortcut does not apply.
        if (count == 1 && DragQueryFileW(hDrop, 0, szFile, ARRAYSIZE(szFile)) != 0)
        {
            attrs = GetFileAttributesW(szFile);
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY))
            {
                OpenFolderInTree(szFile);
                DragFinish(hDrop);
                SetForegroundWindow(hWnd);
                *pResult = 0;
                return TRUE;
            }
        }

        for (i = 0; i < count; ++i)
        {
            if (DragQueryFileW(hDrop, i, szFile, ARRAYSIZE(szFile)) == 0)
                continue;

            // Folder in a mixed drag: ignored, instead of trying to open it as a
            // file and showing "Cannot open the file".
            attrs = GetFileAttributesW(szFile);
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY))
                continue;

            EditorOpenDropped(szFile);
        }

        DragFinish(hDrop);
        SetForegroundWindow(hWnd);
        *pResult = 0;
        return TRUE;
    }

    if (msg == WM_TIMER)
    {
        if (wParam == CARET_SHAPE_TIMER)
        {
            CheckOverwriteCaretShape();
            *pResult = 0;
            return TRUE;
        }
        if (wParam == NOTBAD_CODE_HIGHLIGHT_TIMER)
        {
            EditorProcessViewportHighlight();
            *pResult = 0;
            return TRUE;
        }
        return FALSE;
    }

    if (msg == WM_COMMAND)
    {
        HWND hCtl = (HWND)lParam;
        Document* pCtlDoc = DocFromEdit(hCtl);

        // Notbad menu/shortcut commands (File Tree, tabs and features).
        if (hCtl == NULL)
        {
            UINT id = LOWORD(wParam);

            if (NbHandleTreeCommand(hWnd, id) ||
                NbHandleTabCommand(id) ||
                NbHandleFeatureCommand(hWnd, id))
            {
                *pResult = 0;
                return TRUE;
            }
        }

        if (pCtlDoc != NULL)
        {
            if (HIWORD(wParam) == EN_CHANGE)
            {
                // Any new edit breaks the Replace All grouping.
                NbDoc(pCtlDoc)->bReplaceAllPending = FALSE;
                DocUpdateTabTitle(pCtlDoc);
                EditorUpdateHorizontalScrollBar(hCtl);
                if (pCtlDoc == g_pActiveDoc)
                {
                    UpdateWindowTitle();
                    UpdateStatusBar();
                    NbLineNumbersOnEdit(hCtl);
                    EditorInvalidateUniversalHighlight(pCtlDoc);
                    EditorUpdateCurrentLineHighlight(hCtl);
                    EditorUpdateCaretShape(hCtl);
                }
                UpdateEditMenuState(g_hWndMain);
            }
            *pResult = 0;
            return TRUE;
        }
        return FALSE;
    }

    if (msg == WM_NOTIFY)
    {
        NMHDR* hdr = (NMHDR*)lParam;

        if (hdr->hwndFrom == g_hWndTabs && hdr->code == TCN_SELCHANGE)
        {
            if (!g_bUpdatingTabs)
            {
                int index = TabCtrl_GetCurSel(g_hWndTabs);
                if (index >= 0 && index < (int)g_documents.size())
                    DocActivate(g_documents[index]);
            }
            *pResult = 0;
            return TRUE;
        }

        if (hdr->code == EN_VSCROLL && DocFromEdit(hdr->hwndFrom) == g_pActiveDoc)
        {
            Document* pScrollDoc = DocFromEdit(hdr->hwndFrom);

            InvalidateLineNumbers();
            if (pScrollDoc != NULL)
                EditorScheduleUniversalHighlight(pScrollDoc);
            *pResult = 0;
            return TRUE;
        }

        if (hdr->code == EN_SELCHANGE && DocFromEdit(hdr->hwndFrom) == g_pActiveDoc)
        {
            EditorUpdateCurrentLineHighlight(hdr->hwndFrom);
            EditorUpdateCaretShape(hdr->hwndFrom);
            {
                Document* pSelDoc = DocFromEdit(hdr->hwndFrom);

                // Reapplies again after RichEdit finishes handling the click.
                if (pSelDoc != NULL && NbDoc(pSelDoc)->bOverwrite)
                    PostMessageW(hWnd, GetReapplyCaretMessage(), 0, (LPARAM)hdr->hwndFrom);

                // Ctrl+Home, PageUp/PageDown and clicks that scroll the screen do
                // not go through EN_VSCROLL. Comparing the first visible line
                // covers those jumps without rescheduling the viewport on every key.
                if (pSelDoc != NULL)
                {
                    CHARRANGE cr = {};
                    int firstVisible;

                    SendMessageW(hdr->hwndFrom, EM_EXGETSEL, 0, (LPARAM)&cr);
                    firstVisible = (int)SendMessageW(hdr->hwndFrom,
                                                    EM_GETFIRSTVISIBLELINE, 0, 0);

                    if (firstVisible != NbDoc(pSelDoc)->codeHighlightViewFirstLine ||
                        cr.cpMax < NbDoc(pSelDoc)->codeHighlightViewStart ||
                        cr.cpMax > NbDoc(pSelDoc)->codeHighlightViewEnd)
                    {
                        NbDoc(pSelDoc)->codeHighlightViewFirstLine = firstVisible;
                        EditorScheduleUniversalHighlight(pSelDoc);
                    }
                }
            }
            UpdateStatusBar();
            UpdateEditMenuState(hWnd);
            *pResult = 0;
            return TRUE;
        }

        if (g_hWndTree != NULL && hdr->hwndFrom == g_hWndTree)
            return NbHandleTreeNotify(hWnd, hdr, lParam, pResult);
    }

    // Tree item drag: the state lives in the Notbad layer, so these messages are
    // consumed here before the base layout handler.
    if (g_bTreeItemDrag)
    {
        switch (msg)
        {
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT)
            {
                SetCursor(LoadCursorW(NULL,
                    g_bTreeDragDropItem != NULL ? IDC_SIZENS : IDC_NO));
                *pResult = TRUE;
                return TRUE;
            }
            break;

        case WM_MOUSEMOVE:
        {
            POINT pt;
            HTREEITEM hTarget;
            TVHITTESTINFO ht = {};
            BOOL overInvalid = FALSE;

            GetCursorPos(&pt);
            ScreenToClient(g_hWndTree, &pt);

            if (g_hTreeDragImage != NULL)
                ImageList_DragMove(pt.x, pt.y);

            ht.pt = pt;
            hTarget = TreeView_HitTest(g_hWndTree, &ht);
            if ((ht.flags & TVHT_ONITEM) == 0)
                hTarget = NULL;

            if (hTarget != NULL &&
                !TreeDropTargetIsValid(hTarget, g_treeItemDragSrc.c_str(), TRUE))
            {
                hTarget = NULL;
                overInvalid = TRUE;
            }

            g_bTreeDragDropItem = hTarget;
            if (g_hTreeDragImage != NULL)
                ImageList_DragShowNolock(FALSE);
            TreeView_SelectDropTarget(g_hWndTree, hTarget);
            if (g_hTreeDragImage != NULL)
                ImageList_DragShowNolock(TRUE);

            if (hTarget != NULL)
                SetCursor(LoadCursorW(NULL, IDC_SIZENS));
            else if (overInvalid)
                SetCursor(LoadCursorW(NULL, IDC_NO));
            else
                SetCursor(LoadCursorW(NULL, IDC_ARROW));
            *pResult = 0;
            return TRUE;
        }

        case WM_LBUTTONUP:
        {
            HTREEITEM hTarget = g_bTreeDragDropItem;
            std::wstring srcPath = g_treeItemDragSrc;
            WCHAR szDir[MAX_FILE_PATH];

            TreeItemDragEnd();

            if (hTarget != NULL && !srcPath.empty() &&
                GetTreeTargetDirectory(hTarget, szDir, ARRAYSIZE(szDir)))
            {
                TreeCopyOrMoveItem(srcPath.c_str(), szDir, TRUE);
            }
            *pResult = 0;
            return TRUE;
        }

        case WM_CAPTURECHANGED:
            TreeItemDragEnd();
            *pResult = 0;
            return TRUE;
        }
    }

    return FALSE;
}

// ===========================================================================
// File Tree - core. Includes creation/population/refresh, open folder, state
// persistence and toggle. Operations (rename/copy/delete/drag) and handlers are
// handled elsewhere.
// ===========================================================================

#define TREE_SPLITTER_WIDTH  5
#define TREE_MIN_WIDTH       100
#define EDITOR_MIN_WIDTH     150

BOOL IsTreeVisible(void)
{
    return g_hWndTree != NULL &&
           (GetWindowLongW(g_hWndTree, GWL_STYLE) & WS_VISIBLE) != 0;
}

int ClampTreeWidth(int width, int clientWidth)
{
    int maxWidth = clientWidth - TREE_SPLITTER_WIDTH - EDITOR_MIN_WIDTH;

    if (width > maxWidth)
        width = maxWidth;
    if (width < TREE_MIN_WIDTH)
        width = TREE_MIN_WIDTH;
    return width;
}

// Splitter bar area (main window client coordinates).
BOOL GetTreeSplitterRect(RECT* prc)
{
    RECT rcTree;

    if (!IsTreeVisible() || g_hWndMain == NULL)
        return FALSE;

    GetWindowRect(g_hWndTree, &rcTree);
    MapWindowPoints(NULL, g_hWndMain, (POINT*)&rcTree, 2);

    prc->left   = rcTree.right;
    prc->right  = rcTree.right + TREE_SPLITTER_WIDTH;
    prc->top    = rcTree.top;
    prc->bottom = rcTree.bottom;
    return TRUE;
}

void TreeRestoreFocus(void)
{
    if (g_hWndTree != NULL)
        SetFocus(g_hWndTree);
}

WCHAR* GetTreeItemPath(HTREEITEM hItem)
{
    TVITEMW item = {};

    if (g_hWndTree == NULL || hItem == NULL)
        return NULL;

    item.mask = TVIF_PARAM;
    item.hItem = hItem;
    if (!TreeView_GetItem(g_hWndTree, &item))
        return NULL;

    return (WCHAR*)item.lParam;
}

static void FreeTreeItem(HTREEITEM hItem)
{
    HTREEITEM child;
    TVITEMW item = {};

    if (g_hWndTree == NULL || hItem == NULL)
        return;

    child = TreeView_GetChild(g_hWndTree, hItem);
    while (child != NULL)
    {
        HTREEITEM next = TreeView_GetNextSibling(g_hWndTree, child);
        FreeTreeItem(child);
        child = next;
    }

    item.mask = TVIF_PARAM;
    item.hItem = hItem;
    if (TreeView_GetItem(g_hWndTree, &item))
        delete[] (WCHAR*)item.lParam;
}

void ClearFileTree(void)
{
    HTREEITEM root;

    if (g_hWndTree == NULL)
        return;

    root = TreeView_GetRoot(g_hWndTree);
    while (root != NULL)
    {
        HTREEITEM next = TreeView_GetNextSibling(g_hWndTree, root);
        FreeTreeItem(root);
        root = next;
    }

    TreeView_DeleteAllItems(g_hWndTree);
}

static HIMAGELIST GetShellImageList(void)
{
    SHFILEINFOW sfi = {};

    return (HIMAGELIST)SHGetFileInfoW(L"C:\\", 0, &sfi, sizeof(sfi),
                                      SHGFI_SYSICONINDEX | SHGFI_SMALLICON);
}

static int GetTreeIconIndex(LPCWSTR lpPath, DWORD dwAttributes)
{
    SHFILEINFOW sfi = {};

    if (SHGetFileInfoW(lpPath, dwAttributes, &sfi, sizeof(sfi),
                       SHGFI_SYSICONINDEX | SHGFI_SMALLICON))
        return sfi.iIcon;

    return 0;
}

static BOOL CreateFileTree(HWND hWnd)
{
    if (g_hWndTree != NULL)
        return TRUE;

    g_hWndTree = CreateWindowExW(WS_EX_CLIENTEDGE, WC_TREEVIEWW, NULL,
                                  WS_CHILD | WS_VISIBLE | TVS_HASBUTTONS |
                                  TVS_HASLINES | TVS_LINESATROOT |
                                  TVS_SHOWSELALWAYS | TVS_EDITLABELS,
                                 0, 0, 0, 0,
                                 hWnd, (HMENU)(INT_PTR)ID_TREE,
                                 g_hInstance, NULL);
    if (g_hWndTree == NULL)
        return FALSE;

    SendMessageW(g_hWndTree, WM_SETFONT,
                 (WPARAM)(g_hFontMenu != NULL ? g_hFontMenu : g_hFontStatus), TRUE);

    // TreeView double buffering: without it, it erases the background and paints
    // the items on every resize, which flickers during the splitter drag.
#ifndef TVS_EX_DOUBLEBUFFER
#define TVS_EX_DOUBLEBUFFER 0x0004
#endif
    SendMessageW(g_hWndTree, TVM_SETEXTENDEDSTYLE,
                 TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);

    HIMAGELIST himl = GetShellImageList();
    if (himl != NULL)
        TreeView_SetImageList(g_hWndTree, himl, TVSIL_NORMAL);

    return TRUE;
}

void JoinTreePath(LPWSTR lpBuffer, size_t cchBuffer,
                  LPCWSTR lpDirectory, LPCWSTR lpName)
{
    size_t length = lstrlenW(lpDirectory);

    if (length > 0 &&
        (lpDirectory[length - 1] == L'\\' || lpDirectory[length - 1] == L'/'))
    {
        StringCchPrintfW(lpBuffer, cchBuffer, L"%s%s", lpDirectory, lpName);
    }
    else
    {
        StringCchPrintfW(lpBuffer, cchBuffer, L"%s\\%s", lpDirectory, lpName);
    }
}

struct TreeEntry
{
    std::wstring name;
    BOOL         bDirectory;
    DWORD        attributes;
};

static BOOL TreePathIsOpenDoc(LPCWSTR lpPath)
{
    size_t i;

    for (i = 0; i < g_documents.size(); ++i)
    {
        if (g_documents[i]->bHasPath &&
            lstrcmpiW(g_documents[i]->szFilePath, lpPath) == 0)
            return TRUE;
    }
    return FALSE;
}

// Folders first, then files; each group in alphabetical order.
static bool TreeEntryLess(const TreeEntry& a, const TreeEntry& b)
{
    if (a.bDirectory != b.bDirectory)
        return a.bDirectory != FALSE;

    return StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0;
}

void PopulateTreeItem(HTREEITEM hParent, LPCWSTR lpPath)
{
    WCHAR szPattern[MAX_FILE_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE hFind;
    std::vector<TreeEntry> entries;
    size_t i;

    JoinTreePath(szPattern, ARRAYSIZE(szPattern), lpPath, L"*");
    hFind = FindFirstFileW(szPattern, &fd);
    if (hFind == INVALID_HANDLE_VALUE)
        return;

    do
    {
        TreeEntry entry;

        if (lstrcmpW(fd.cFileName, L".") == 0 ||
            lstrcmpW(fd.cFileName, L"..") == 0)
            continue;

        entry.name = fd.cFileName;
        entry.bDirectory = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        entry.attributes = fd.dwFileAttributes;
        entries.push_back(entry);
    }
    while (FindNextFileW(hFind, &fd));

    FindClose(hFind);

    std::sort(entries.begin(), entries.end(), TreeEntryLess);

    for (i = 0; i < entries.size(); ++i)
    {
        WCHAR* pszItemPath;
        int icon;
        TVINSERTSTRUCTW tvis = {};

        pszItemPath = new WCHAR[MAX_FILE_PATH];
        JoinTreePath(pszItemPath, MAX_FILE_PATH, lpPath, entries[i].name.c_str());

        icon = GetTreeIconIndex(pszItemPath, entries[i].attributes);

        tvis.hParent = hParent;
        tvis.hInsertAfter = TVI_LAST;
        tvis.item.mask = TVIF_TEXT | TVIF_IMAGE | TVIF_SELECTEDIMAGE |
                         TVIF_PARAM | TVIF_CHILDREN | TVIF_STATE;
        tvis.item.pszText = (LPWSTR)entries[i].name.c_str();
        tvis.item.iImage = icon;
        tvis.item.iSelectedImage = icon;
        tvis.item.lParam = (LPARAM)pszItemPath;
        tvis.item.cChildren = entries[i].bDirectory ? 1 : 0;
        tvis.item.stateMask = TVIS_BOLD;
        tvis.item.state = (!entries[i].bDirectory && TreePathIsOpenDoc(pszItemPath))
                        ? TVIS_BOLD : 0;

        if (TreeView_InsertItem(g_hWndTree, &tvis) == NULL)
            delete[] pszItemPath;
    }
}

// Bold for tree files that are open in some tab.
static void UpdateTreeMarksFrom(HTREEITEM hItem)
{
    while (hItem != NULL)
    {
        HTREEITEM hChild = TreeView_GetChild(g_hWndTree, hItem);
        WCHAR* pszPath = GetTreeItemPath(hItem);

        if (hChild != NULL)
        {
            UpdateTreeMarksFrom(hChild);
        }
        else if (pszPath != NULL)
        {
            BOOL bOpen = TreePathIsOpenDoc(pszPath);
            BOOL bBold = (TreeView_GetItemState(g_hWndTree, hItem, TVIS_BOLD) & TVIS_BOLD) != 0;

            if (bOpen != bBold)
                TreeView_SetItemState(g_hWndTree, hItem, bOpen ? TVIS_BOLD : 0, TVIS_BOLD);
        }

        hItem = TreeView_GetNextSibling(g_hWndTree, hItem);
    }
}

void UpdateTreeOpenMarks(void)
{
    if (g_hWndTree == NULL)
        return;

    UpdateTreeMarksFrom(TreeView_GetRoot(g_hWndTree));
}

BOOL GetTreeTargetDirectory(HTREEITEM hItem, LPWSTR lpDir, int cchDir)
{
    WCHAR* pszPath;

    if (g_hWndTree == NULL || lpDir == NULL || cchDir <= 0)
        return FALSE;

    lpDir[0] = L'\0';

    if (hItem == NULL)
        hItem = TreeView_GetSelection(g_hWndTree);
    if (hItem == NULL)
        hItem = TreeView_GetRoot(g_hWndTree);
    if (hItem == NULL)
        return FALSE;

    pszPath = GetTreeItemPath(hItem);
    if (pszPath == NULL)
        return FALSE;

    if (PathIsDirectoryW(pszPath))
        StringCchCopyW(lpDir, cchDir, pszPath);
    else
    {
        StringCchCopyW(lpDir, cchDir, pszPath);
        PathRemoveFileSpecW(lpDir);
    }

    return lpDir[0] != L'\0';
}

HTREEITEM FindTreeItemByPath(HTREEITEM hItem, LPCWSTR lpPath)
{
    while (hItem != NULL)
    {
        WCHAR* pszPath = GetTreeItemPath(hItem);

        if (pszPath != NULL && lstrcmpiW(pszPath, lpPath) == 0)
            return hItem;

        HTREEITEM hFound = FindTreeItemByPath(TreeView_GetChild(g_hWndTree, hItem), lpPath);
        if (hFound != NULL)
            return hFound;

        hItem = TreeView_GetNextSibling(g_hWndTree, hItem);
    }

    return NULL;
}

static HTREEITEM BuildTreeRoot(LPCWSTR lpPath)
{
    LPCWSTR lpName;
    WCHAR* pszRoot;
    HTREEITEM hRoot;
    TVINSERTSTRUCTW tvis = {};

    pszRoot = new WCHAR[MAX_FILE_PATH];
    if (pszRoot == NULL)
        return NULL;

    StringCchCopyW(pszRoot, MAX_FILE_PATH, lpPath);

    lpName = PathFindFileNameW(lpPath);
    if (lpName == NULL || lpName[0] == L'\0')
        lpName = lpPath;

    tvis.hParent = TVI_ROOT;
    tvis.hInsertAfter = TVI_ROOT;
    tvis.item.mask = TVIF_TEXT | TVIF_IMAGE | TVIF_SELECTEDIMAGE |
                     TVIF_PARAM | TVIF_CHILDREN;
    tvis.item.pszText = (LPWSTR)lpName;
    tvis.item.iImage = GetTreeIconIndex(lpPath, FILE_ATTRIBUTE_DIRECTORY);
    tvis.item.iSelectedImage = tvis.item.iImage;
    tvis.item.lParam = (LPARAM)pszRoot;
    tvis.item.cChildren = 1;

    hRoot = TreeView_InsertItem(g_hWndTree, &tvis);
    if (hRoot == NULL)
        delete[] pszRoot;

    return hRoot;
}

void OpenFolderInTree(LPCWSTR lpPath)
{
    HTREEITEM hRoot;

    if (!CreateFileTree(g_hWndMain))
        return;

    ClearFileTree();

    hRoot = BuildTreeRoot(lpPath);
    if (hRoot == NULL)
        return;

    ShowWindow(g_hWndTree, SW_SHOW);
    TreeView_Expand(g_hWndTree, hRoot, TVE_EXPAND);
    LayoutMainWindow();
    UpdateEditMenuState(g_hWndMain);
}

// Stores the paths of expanded folders (and the selected item) before rebuilding
// the tree.
static void CollectTreeState(HTREEITEM hItem, std::vector<std::wstring>& expanded)
{
    while (hItem != NULL)
    {
        UINT state = TreeView_GetItemState(g_hWndTree, hItem, TVIS_EXPANDED);

        if (state & TVIS_EXPANDED)
        {
            WCHAR* pszPath = GetTreeItemPath(hItem);
            if (pszPath != NULL)
                expanded.push_back(pszPath);
            CollectTreeState(TreeView_GetChild(g_hWndTree, hItem), expanded);
        }

        hItem = TreeView_GetNextSibling(g_hWndTree, hItem);
    }
}

static BOOL TreePathIsExpanded(const std::vector<std::wstring>& expanded, LPCWSTR lpPath)
{
    size_t i;

    for (i = 0; i < expanded.size(); ++i)
    {
        if (lstrcmpiW(expanded[i].c_str(), lpPath) == 0)
            return TRUE;
    }
    return FALSE;
}

// Re-expands the folders that were open (the content is re-read from disk by
// TVN_ITEMEXPANDING) and finds the selected item again.
static void RestoreTreeState(HTREEITEM hItem, const std::vector<std::wstring>& expanded,
                             LPCWSTR lpSelected, HTREEITEM* phSelected)
{
    while (hItem != NULL)
    {
        WCHAR* pszPath = GetTreeItemPath(hItem);

        if (pszPath != NULL)
        {
            if (lpSelected[0] != L'\0' && lstrcmpiW(pszPath, lpSelected) == 0)
                *phSelected = hItem;

            if (TreePathIsExpanded(expanded, pszPath))
            {
                TreeView_Expand(g_hWndTree, hItem, TVE_EXPAND);
                RestoreTreeState(TreeView_GetChild(g_hWndTree, hItem), expanded,
                                 lpSelected, phSelected);
            }
        }

        hItem = TreeView_GetNextSibling(g_hWndTree, hItem);
    }
}

void RefreshFileTree(void)
{
    std::vector<std::wstring> expanded;
    std::wstring rootPath;
    std::wstring selPath;
    HTREEITEM hRoot;
    HTREEITEM hSelected = NULL;
    WCHAR* pszPath;

    if (g_hWndTree == NULL)
        return;

    hRoot = TreeView_GetRoot(g_hWndTree);
    pszPath = GetTreeItemPath(hRoot);
    if (pszPath == NULL)
        return;

    rootPath = pszPath;

    pszPath = GetTreeItemPath(TreeView_GetSelection(g_hWndTree));
    if (pszPath != NULL)
        selPath = pszPath;

    CollectTreeState(hRoot, expanded);

    SendMessageW(g_hWndTree, WM_SETREDRAW, FALSE, 0);

    ClearFileTree();
    hRoot = BuildTreeRoot(rootPath.c_str());
    if (hRoot != NULL)
    {
        // The root always stays expanded.
        if (!TreePathIsExpanded(expanded, rootPath.c_str()))
            expanded.push_back(rootPath);

        RestoreTreeState(hRoot, expanded, selPath.c_str(), &hSelected);
        if (hSelected != NULL)
            TreeView_SelectItem(g_hWndTree, hSelected);
    }

    SendMessageW(g_hWndTree, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_hWndTree, NULL, TRUE);
}

void OpenFolderDialog(HWND hWnd)
{
    IFileOpenDialog* pDialog = NULL;
    HRESULT hr;

    hr = CoCreateInstance(CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                          IID_PPV_ARGS(&pDialog));
    if (FAILED(hr) || pDialog == NULL)
        return;

    DWORD options = 0;
    if (SUCCEEDED(pDialog->GetOptions(&options)))
    {
        pDialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM |
                            FOS_PATHMUSTEXIST);
    }

    if (SUCCEEDED(pDialog->Show(hWnd)))
    {
        IShellItem* pItem = NULL;
        if (SUCCEEDED(pDialog->GetResult(&pItem)))
        {
            PWSTR pszPath = NULL;
            if (SUCCEEDED(pItem->GetDisplayName(SIGDN_FILESYSPATH, &pszPath)) &&
                pszPath != NULL)
            {
                OpenFolderInTree(pszPath);
                CoTaskMemFree(pszPath);
            }
            pItem->Release();
        }
    }

    pDialog->Release();
}

void OpenPathFromTree(LPCWSTR lpPath)
{
    DWORD attrs;
    size_t i;

    if (lpPath == NULL || lpPath[0] == L'\0')
        return;

    attrs = GetFileAttributesW(lpPath);
    if (attrs == INVALID_FILE_ATTRIBUTES ||
        (attrs & FILE_ATTRIBUTE_DIRECTORY))
        return;

    for (i = 0; i < g_documents.size(); ++i)
    {
        if (g_documents[i]->bHasPath &&
            lstrcmpiW(g_documents[i]->szFilePath, lpPath) == 0)
        {
            DocActivate(g_documents[i]);
            return;
        }
    }

    EditorOpen(lpPath);
}

// Saves the tree state to the registry: root folder, whether it is visible,
// expanded folders and selected item. Called when closing the program, before
// the tree is destroyed. With no tree (no folder open) it clears what was there.
void SaveFileTreeState(void)
{
    std::vector<std::wstring> expanded;
    std::wstring rootPath;
    std::wstring selPath;
    HTREEITEM hRoot;
    WCHAR* pszPath;

    if (g_hWndTree == NULL)
    {
        SettingsSaveTree(L"", FALSE, expanded, L"");
        return;
    }

    hRoot = TreeView_GetRoot(g_hWndTree);
    pszPath = GetTreeItemPath(hRoot);
    if (pszPath == NULL)
    {
        SettingsSaveTree(L"", FALSE, expanded, L"");
        return;
    }

    rootPath = pszPath;

    pszPath = GetTreeItemPath(TreeView_GetSelection(g_hWndTree));
    if (pszPath != NULL)
        selPath = pszPath;

    CollectTreeState(hRoot, expanded);

    // IsTreeVisible looks at the tree's own WS_VISIBLE style; IsWindowVisible
    // would return FALSE here, because the main window is already hidden on close.
    SettingsSaveTree(rootPath.c_str(), IsTreeVisible(), expanded, selPath.c_str());
}

// Recreates the tree saved in the previous session, with the same expanded folders
// and the same selected item, visible or hidden as it was. If the root folder no
// longer exists, the tree is not created.
void RestoreSavedFileTree(void)
{
    std::vector<std::wstring> expanded;
    std::wstring rootPath;
    std::wstring selPath;
    HTREEITEM hRoot;
    HTREEITEM hSelected = NULL;
    BOOL bVisible = TRUE;
    DWORD attrs;

    if (g_hWndTree != NULL)
        return;

    if (!SettingsLoadTree(rootPath, &bVisible, expanded, selPath))
        return;

    attrs = GetFileAttributesW(rootPath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY))
        return;

    if (!CreateFileTree(g_hWndMain))
        return;

    // Created hidden when it was hidden, to avoid flicker at startup.
    if (!bVisible)
        ShowWindow(g_hWndTree, SW_HIDE);

    SendMessageW(g_hWndTree, WM_SETREDRAW, FALSE, 0);

    ClearFileTree();
    hRoot = BuildTreeRoot(rootPath.c_str());
    if (hRoot != NULL)
    {
        // The root always stays expanded.
        if (!TreePathIsExpanded(expanded, rootPath.c_str()))
            expanded.push_back(rootPath);

        RestoreTreeState(hRoot, expanded, selPath.c_str(), &hSelected);
        if (hSelected != NULL)
            TreeView_SelectItem(g_hWndTree, hSelected);
    }

    SendMessageW(g_hWndTree, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(g_hWndTree, NULL, TRUE);

    LayoutMainWindow();
    UpdateEditMenuState(g_hWndMain);
}

void ToggleFileTree(void)
{
    if (g_hWndTree == NULL)
        return;

    if (IsWindowVisible(g_hWndTree))
    {
        ShowWindow(g_hWndTree, SW_HIDE);
    }
    else
    {
        RefreshFileTree();
        ShowWindow(g_hWndTree, SW_SHOW);
    }
    LayoutMainWindow();
    UpdateEditMenuState(g_hWndMain);
}


// ===========================================================================
// File Tree - operations, undo, clipboard and label edit.
// ===========================================================================

// Fwd decls: undo machinery (defined further below), used by the tree ops before
// their position in the file.
enum TreeUndoKind
{
    TREE_UNDO_NONE = 0,
    TREE_UNDO_RENAME,
    TREE_UNDO_MOVE,
    TREE_UNDO_COPY,
    TREE_UNDO_CREATE,
    TREE_UNDO_DELETE
};
static void TreeUndoRecord(TreeUndoKind kind, LPCWSTR lpSrc, LPCWSTR lpDst);
static void TreeUndoClear(void);
BOOL TreeUndoLastOperation(void);

std::wstring g_treeClipboardPath;
BOOL g_treeCutPending = FALSE;
static void TreeSetCutMark(LPCWSTR lpPath, BOOL bCut);

// Newly created item (file/folder) during the initial rename. If the user cancels
// with ESC, the generated item is deleted.
static std::wstring g_treePendingCreatePath;

// Message posted by TVN_ENDLABELEDITW with the new path (heap). The tree rebuild
// happens AFTER the TreeView finishes processing the notification: rebuilding
// inside it left the TreeView with invalid item handles, and it wrote the new text
// to the wrong item (the folder right above showed the file name until the next
// update).
UINT GetTreeRenameDoneMessage(void)
{
    static UINT s_msg = 0;

    if (s_msg == 0)
        s_msg = RegisterWindowMessageW(L"Notbad.TreeRenameDone");
    return s_msg;
}

void RefreshFileTreeView(void)
{
    RefreshFileTree();

    // Reapplies the cut state after the tree rebuild.
    if (g_treeCutPending && !g_treeClipboardPath.empty())
        TreeSetCutMark(g_treeClipboardPath.c_str(), TRUE);
}

BOOL GetTreeTargetDirectoryForSave(LPWSTR lpDir, int cchDir)
{
    if (g_hWndTree == NULL || lpDir == NULL || cchDir <= 0)
        return FALSE;
    if (!IsTreeVisible())
        return FALSE;
    if (GetFocus() != g_hWndTree)
        return FALSE;

    return GetTreeTargetDirectory(TreeView_GetSelection(g_hWndTree), lpDir, cchDir);
}

static void TreeSplitCopyNumber(LPCWSTR lpStem, LPWSTR lpBase, int cchBase, int* pnStart)
{
    int len = lstrlenW(lpStem);
    int i = len - 1;
    int num = 0;
    int place = 1;

    *pnStart = 2;
    StringCchCopyW(lpBase, cchBase, lpStem);

    if (i < 0 || lpStem[i] != L')')
        return;

    --i;
    if (i < 0 || lpStem[i] < L'0' || lpStem[i] > L'9')
        return;

    while (i >= 0 && lpStem[i] >= L'0' && lpStem[i] <= L'9')
    {
        num += (lpStem[i] - L'0') * place;
        place *= 10;
        --i;
    }

    if (i < 0 || lpStem[i] != L'(')
        return;
    if (i > 0 && lpStem[i - 1] != L' ')
        return;

    if (i > 0)
        StringCchCopyNW(lpBase, cchBase, lpStem, i - 1);
    else
        lpBase[0] = L'\0';

    if (num < 1)
        num = 1;
    *pnStart = num + 1;
}

// "name (<n>)<ext>": resolves a name conflict at the destination by incrementing n.
static BOOL TreeMakeUniquePath(LPCWSTR lpDir, LPCWSTR lpDesired, LPWSTR lpOut, int cchOut)
{
    WCHAR szBase[MAX_PATH];
    WCHAR szExt[MAX_PATH];
    WCHAR szStem[MAX_PATH];
    WCHAR szName[MAX_PATH];
    WCHAR szPath[MAX_FILE_PATH];
    size_t nameLen;
    size_t extLen;
    int nStart;

    if (lpDir == NULL || lpDesired == NULL || lpOut == NULL || cchOut <= 0)
        return FALSE;

    StringCchCopyW(szName, ARRAYSIZE(szName), lpDesired);

    {
        LPCWSTR lpExt = PathFindExtensionW(szName);

        if (lpExt != NULL && lpExt[0] != L'\0' && lpExt != szName)
        {
            StringCchCopyW(szExt, ARRAYSIZE(szExt), lpExt);
            extLen = lstrlenW(szExt);
            nameLen = lstrlenW(szName);
            if (extLen < nameLen)
                nameLen -= extLen;
            StringCchCopyNW(szBase, ARRAYSIZE(szBase), szName, nameLen);
            szBase[nameLen] = L'\0';
        }
        else
        {
            StringCchCopyW(szBase, ARRAYSIZE(szBase), szName);
            szExt[0] = L'\0';
        }
    }

    TreeSplitCopyNumber(szBase, szStem, ARRAYSIZE(szStem), &nStart);

    // Attempt 1: the desired name.
    StringCchCopyW(szName, ARRAYSIZE(szName), lpDesired);
    JoinTreePath(szPath, ARRAYSIZE(szPath), lpDir, szName);
    if (GetFileAttributesW(szPath) == INVALID_FILE_ATTRIBUTES)
    {
        StringCchCopyW(lpOut, cchOut, szPath);
        return TRUE;
    }

    // Subsequent attempts: stem (n).ext, n starting at nStart.
    for (int n = nStart; n < 10000; ++n)
    {
        StringCchPrintfW(szName, ARRAYSIZE(szName), L"%s (%d)%s", szStem, n, szExt);
        JoinTreePath(szPath, ARRAYSIZE(szPath), lpDir, szName);
        if (GetFileAttributesW(szPath) == INVALID_FILE_ATTRIBUTES)
        {
            StringCchCopyW(lpOut, cchOut, szPath);
            return TRUE;
        }
    }

    return FALSE;
}

static void TreeUpdateOpenDocsRenamed(LPCWSTR lpOld, LPCWSTR lpNew, BOOL bDir)
{
    size_t oldLen;

    if (lpOld == NULL || lpNew == NULL)
        return;

    oldLen = lstrlenW(lpOld);

    for (size_t i = 0; i < g_documents.size(); ++i)
    {
        Document* pDoc = g_documents[i];
        WCHAR szNew[MAX_FILE_PATH] = {};
        BOOL changed = FALSE;

        if (!pDoc->bHasPath)
            continue;

        if (bDir)
        {
            size_t docLen = lstrlenW(pDoc->szFilePath);

            if (docLen >= oldLen &&
                _wcsnicmp(pDoc->szFilePath, lpOld, oldLen) == 0 &&
                (pDoc->szFilePath[oldLen] == L'\0' || pDoc->szFilePath[oldLen] == L'\\' ||
                 pDoc->szFilePath[oldLen] == L'/'))
            {
                StringCchCopyW(szNew, ARRAYSIZE(szNew), lpNew);
                StringCchCatW(szNew, ARRAYSIZE(szNew), pDoc->szFilePath + oldLen);
                changed = TRUE;
            }
        }
        else if (lstrcmpiW(pDoc->szFilePath, lpOld) == 0)
        {
            StringCchCopyW(szNew, ARRAYSIZE(szNew), lpNew);
            changed = TRUE;
        }

        if (!changed)
            continue;

        StringCchCopyW(pDoc->szFilePath, ARRAYSIZE(pDoc->szFilePath), szNew);
        StringCchCopyW(pDoc->szFileTitle, ARRAYSIZE(pDoc->szFileTitle),
                       PathFindFileNameW(szNew));
        DocUpdateTabTitle(pDoc);

        if (pDoc == g_pActiveDoc)
        {
            UpdateWindowTitle();
            UpdateStatusBar();
            UpdateEditMenuState(g_hWndMain);
        }
    }
}

void TreeBeginRename(HTREEITEM hItem)
{
    if (g_hWndTree == NULL || hItem == NULL)
        return;
    if (hItem == TreeView_GetRoot(g_hWndTree))
        return;   // the root is not renameable

    SetFocus(g_hWndTree);
    TreeView_EditLabel(g_hWndTree, hItem);
}

static HTREEITEM TreeSelectionNotRoot(void)
{
    HTREEITEM hItem;

    if (g_hWndTree == NULL)
        return NULL;

    hItem = TreeView_GetSelection(g_hWndTree);
    if (hItem == NULL || hItem == TreeView_GetRoot(g_hWndTree))
        return NULL;

    return hItem;
}

// Destination folder for tree creations: the selected folder; a selected file
// leads to the parent folder; no selection uses the root.
static BOOL TreeResolveCreateTargetDirectory(LPWSTR lpDir, int cchDir)
{
    HTREEITEM hTarget;
    WCHAR* pszSel;

    if (lpDir == NULL || cchDir <= 0)
        return FALSE;

    lpDir[0] = L'\0';

    hTarget = TreeView_GetSelection(g_hWndTree);
    pszSel = (hTarget != NULL) ? GetTreeItemPath(hTarget) : NULL;

    if (pszSel != NULL)
    {
        if (PathIsDirectoryW(pszSel))
        {
            StringCchCopyW(lpDir, cchDir, pszSel);
        }
        else
        {
            StringCchCopyW(lpDir, cchDir, pszSel);
            PathRemoveFileSpecW(lpDir);
        }
    }
    else
    {
        HTREEITEM hRoot = TreeView_GetRoot(g_hWndTree);
        WCHAR* pszRoot = (hRoot != NULL) ? GetTreeItemPath(hRoot) : NULL;

        if (pszRoot != NULL)
            StringCchCopyW(lpDir, cchDir, pszRoot);
    }

    return lpDir[0] != L'\0';
}

void TreeCreateNewFile(void)
{
    WCHAR szDir[MAX_FILE_PATH];
    WCHAR szPath[MAX_FILE_PATH];
    WCHAR szName[MAX_PATH];
    WCHAR szUntitled[128];
    DWORD attrs;
    int n;
    HANDLE hFile;
    HTREEITEM hItem;

    if (g_hWndTree == NULL)
        return;

    wmemset(szDir, 0, ARRAYSIZE(szDir));

    if (!TreeResolveCreateTargetDirectory(szDir, ARRAYSIZE(szDir)))
        return;

    LoadStringResource(IDS_UNTITLED, szUntitled, ARRAYSIZE(szUntitled));

    // Name by the tab rule (Untitled, Untitled 2...); ignores the ones already used.
    for (n = 1; n < 10000; ++n)
    {
        if (n == 1)
            StringCchCopyW(szName, ARRAYSIZE(szName), szUntitled);
        else
            StringCchPrintfW(szName, ARRAYSIZE(szName), L"%s %d", szUntitled, n);

        JoinTreePath(szPath, ARRAYSIZE(szPath), szDir, szName);
        attrs = GetFileAttributesW(szPath);
        if (attrs == INVALID_FILE_ATTRIBUTES)
            break;
    }
    if (n >= 10000)
        return;

    hFile = CreateFileW(szPath, GENERIC_WRITE, 0, NULL, CREATE_NEW,
                        FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
        return;
    CloseHandle(hFile);

    TreeUndoRecord(TREE_UNDO_CREATE, szPath, NULL);

    g_treePendingCreatePath = szPath;

    RefreshFileTree();
    EditorOpen(szPath);

    // Ensures the destination folder is expanded so the new file is visible and
    // the rename starts (an empty folder is initially closed).
    hItem = FindTreeItemByPath(TreeView_GetRoot(g_hWndTree), szDir);
    if (hItem != NULL)
        TreeView_Expand(g_hWndTree, hItem, TVE_EXPAND);

    hItem = FindTreeItemByPath(TreeView_GetRoot(g_hWndTree), szPath);
    if (hItem != NULL)
    {
        TreeView_SelectItem(g_hWndTree, hItem);
        TreeView_EnsureVisible(g_hWndTree, hItem);
        TreeBeginRename(hItem);
    }
    else
    {
        g_treePendingCreatePath.clear();
    }
}

// Ctrl+Shift+N with focus on the tree: creates an empty folder in the current
// folder (the selected one, the parent of the selected file or the root) and
// starts the rename in the tree, like file creation.
void TreeCreateNewFolder(void)
{
    WCHAR szDir[MAX_FILE_PATH];
    WCHAR szPath[MAX_FILE_PATH];
    WCHAR szName[MAX_PATH];
    WCHAR szNewFolder[128];
    DWORD attrs;
    int n;
    HTREEITEM hItem;

    if (g_hWndTree == NULL)
        return;

    wmemset(szDir, 0, ARRAYSIZE(szDir));

    if (!TreeResolveCreateTargetDirectory(szDir, ARRAYSIZE(szDir)))
        return;

    LoadStringResource(IDS_TREE_NEWFOLDER, szNewFolder, ARRAYSIZE(szNewFolder));

    // "New folder", "New folder 2"...; ignores the ones already used.
    for (n = 1; n < 10000; ++n)
    {
        if (n == 1)
            StringCchCopyW(szName, ARRAYSIZE(szName), szNewFolder);
        else
            StringCchPrintfW(szName, ARRAYSIZE(szName), L"%s %d", szNewFolder, n);

        JoinTreePath(szPath, ARRAYSIZE(szPath), szDir, szName);
        attrs = GetFileAttributesW(szPath);
        if (attrs == INVALID_FILE_ATTRIBUTES)
            break;
    }
    if (n >= 10000)
        return;

    if (!CreateDirectoryW(szPath, NULL))
        return;

    TreeUndoRecord(TREE_UNDO_CREATE, szPath, NULL);

    g_treePendingCreatePath = szPath;

    RefreshFileTree();

    // Ensures the destination folder is expanded so the new folder is visible.
    hItem = FindTreeItemByPath(TreeView_GetRoot(g_hWndTree), szDir);
    if (hItem != NULL)
        TreeView_Expand(g_hWndTree, hItem, TVE_EXPAND);

    hItem = FindTreeItemByPath(TreeView_GetRoot(g_hWndTree), szPath);
    if (hItem != NULL)
    {
        TreeView_SelectItem(g_hWndTree, hItem);
        TreeView_EnsureVisible(g_hWndTree, hItem);
        SetFocus(g_hWndTree);
        TreeBeginRename(hItem);
    }
    else
    {
        g_treePendingCreatePath.clear();
    }
}

BOOL HandleTreeBeginLabelEdit(NMTVDISPINFOW* ptvdi)
{
    if (ptvdi == NULL)
        return TRUE;   // cancel for safety
    if (ptvdi->item.hItem == TreeView_GetRoot(g_hWndTree))
        return TRUE;   // the root is not renameable

    return FALSE;   // allows editing
}

BOOL HandleTreeEndLabelEdit(NMTVDISPINFOW* ptvdi)
{
    WCHAR szOldPath[MAX_FILE_PATH];
    WCHAR szDir[MAX_FILE_PATH];
    WCHAR szNewPath[MAX_FILE_PATH] = {};
    WCHAR szDesired[MAX_PATH];
    BOOL bDir;
    BOOL bCancel;

    if (ptvdi == NULL || ptvdi->item.hItem == NULL)
        return FALSE;

    {
        WCHAR* pszOld = GetTreeItemPath(ptvdi->item.hItem);

        if (pszOld == NULL)
            return FALSE;
        StringCchCopyW(szOldPath, ARRAYSIZE(szOldPath), pszOld);
    }

    bCancel = (ptvdi->item.pszText == NULL || ptvdi->item.pszText[0] == L'\0');

    // ESC (or empty text) on the initial rename of a newly created item:
    // cancels the creation by deleting the generated file/folder.
    if (bCancel)
    {
        if (!g_treePendingCreatePath.empty() &&
            lstrcmpiW(szOldPath, g_treePendingCreatePath.c_str()) == 0)
        {
            BOOL bCreatedDir = PathIsDirectoryW(szOldPath);

            g_treePendingCreatePath.clear();

            if (!bCreatedDir)
            {
                Document* pDoc = DocFindByPath(szOldPath);

                // If the user decides to keep the tab (save), do not delete.
                if (pDoc != NULL && !DocClose(pDoc))
                    return FALSE;
            }

            if (bCreatedDir)
                RemoveDirectoryW(szOldPath);
            else
                DeleteFileW(szOldPath);

            TreeUndoClear();

            // Deferred rebuild: inside the notification the TreeView handles are
            // still in use.
            PostMessageW(g_hWndMain, GetTreeRenameDoneMessage(), 0, 0);
        }
        else
        {
            g_treePendingCreatePath.clear();
        }

        return FALSE;
    }

    // Rename accepted: the item is no longer a "pending creation".
    g_treePendingCreatePath.clear();

    bDir = PathIsDirectoryW(szOldPath);

    StringCchCopyW(szDir, ARRAYSIZE(szDir), szOldPath);
    PathRemoveFileSpecW(szDir);
    StringCchCopyW(szDesired, ARRAYSIZE(szDesired), ptvdi->item.pszText);

    JoinTreePath(szNewPath, ARRAYSIZE(szNewPath), szDir, szDesired);
    if (lstrcmpiW(szNewPath, szOldPath) == 0)
        return FALSE;

    if (GetFileAttributesW(szNewPath) != INVALID_FILE_ATTRIBUTES)
    {
        if (!TreeMakeUniquePath(szDir, szDesired, szNewPath, ARRAYSIZE(szNewPath)))
            return FALSE;
    }

    if (!MoveFileW(szOldPath, szNewPath))
        return FALSE;

    TreeUndoRecord(TREE_UNDO_RENAME, szOldPath, szNewPath);

    TreeUpdateOpenDocsRenamed(szOldPath, szNewPath, bDir);

    // The tree is only rebuilt after the TreeView finishes the notification.
    {
        WCHAR* pszNewItem = new WCHAR[MAX_FILE_PATH];

        if (pszNewItem != NULL)
        {
            StringCchCopyW(pszNewItem, MAX_FILE_PATH, szNewPath);
            PostMessageW(g_hWndMain, GetTreeRenameDoneMessage(), 0, (LPARAM)pszNewItem);
        }
        else
        {
            RefreshFileTree();
        }
        return FALSE;   // the TreeView keeps the label; the message rebuilds the tree
    }
}

#ifndef TVIS_CUT
#define TVIS_CUT 0x0004
#endif

// Tree clipboard: pending cut/copied item (the path), the cut mark (translucent
// icon) and the flag associated with the tree required by the requirement - if
// the user puts something in the global Clipboard, the item returns to normal.
static BOOL g_treeClipboardCut = FALSE;

BOOL TreePathMatchesOrContains(LPCWSTR lpBase, LPCWSTR lpPath)
{
    size_t baseLen;

    if (lpBase == NULL || lpPath == NULL)
        return FALSE;

    baseLen = lstrlenW(lpBase);
    if (_wcsnicmp(lpBase, lpPath, baseLen) != 0)
        return FALSE;

    return lpPath[baseLen] == L'\0' || lpPath[baseLen] == L'\\' || lpPath[baseLen] == L'/';
}

static void TreeSetCutMark(LPCWSTR lpPath, BOOL bCut)
{
    HTREEITEM hItem;

    if (g_hWndTree == NULL || lpPath == NULL)
        return;

    hItem = FindTreeItemByPath(TreeView_GetRoot(g_hWndTree), lpPath);
    if (hItem != NULL)
        TreeView_SetItemState(g_hWndTree, hItem, bCut ? TVIS_CUT : 0, TVIS_CUT);
}

void TreeClearClipboardMark(void)
{
    if (g_treeCutPending)
        TreeSetCutMark(g_treeClipboardPath.c_str(), FALSE);

    g_treeCutPending = FALSE;
    g_treeClipboardCut = FALSE;
    g_treeClipboardPath.clear();
}

void TreeCopyOrMoveItem(LPCWSTR lpSrc, LPCWSTR lpDestDir, BOOL bMove)
{
    WCHAR szSrcDir[MAX_FILE_PATH];
    WCHAR szName[MAX_PATH];
    WCHAR szDest[MAX_FILE_PATH];
    WCHAR szFrom[MAX_FILE_PATH + 2] = {};
    WCHAR szTo[MAX_FILE_PATH + 2] = {};
    SHFILEOPSTRUCTW op = {};
    BOOL bDir;

    if (lpSrc == NULL || lpDestDir == NULL)
        return;

    bDir = PathIsDirectoryW(lpSrc);

    // Pasting into the same folder of a cut does nothing.
    if (bMove)
    {
        StringCchCopyW(szSrcDir, ARRAYSIZE(szSrcDir), lpSrc);
        PathRemoveFileSpecW(szSrcDir);
        if (lstrcmpiW(szSrcDir, lpDestDir) == 0)
            return;
    }

    // Does not go into itself nor into a subfolder of it.
    if (TreePathMatchesOrContains(lpSrc, lpDestDir))
        return;

    StringCchCopyW(szName, ARRAYSIZE(szName), PathFindFileNameW(lpSrc));
    if (!TreeMakeUniquePath(lpDestDir, szName, szDest, ARRAYSIZE(szDest)))
        return;

    StringCchCopyW(szFrom, ARRAYSIZE(szFrom) - 1, lpSrc);
    StringCchCopyW(szTo, ARRAYSIZE(szTo) - 1, szDest);

    op.hwnd = g_hWndMain;
    op.wFunc = bMove ? FO_MOVE : FO_COPY;
    op.pFrom = szFrom;
    op.pTo = szTo;
    op.fFlags = FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;

    if (SHFileOperationW(&op) != 0 || op.fAnyOperationsAborted)
        return;

    if (bMove)
        TreeUpdateOpenDocsRenamed(lpSrc, szDest, bDir);

    TreeUndoRecord(bMove ? TREE_UNDO_MOVE : TREE_UNDO_COPY,
                   bMove ? lpSrc : szDest,
                   bMove ? szDest : NULL);

    // Only the cut is consumed on paste; the copy stays in the tree for repeated
    // pastes (each paste generates the next number).
    if (bMove)
        TreeClearClipboardMark();

    RefreshFileTree();

    {
        HTREEITEM hNew = FindTreeItemByPath(TreeView_GetRoot(g_hWndTree), szDest);

        if (hNew != NULL)
        {
            TreeView_SelectItem(g_hWndTree, hNew);
            TreeView_EnsureVisible(g_hWndTree, hNew);
        }
    }
    SetFocus(g_hWndTree);
}

void HandleTreeClipboardKey(HTREEITEM hItem, WCHAR wVKey)
{
    WCHAR* pszPath;

    if (g_hWndTree == NULL || (GetKeyState(VK_CONTROL) & 0x8000) == 0)
        return;

    if (wVKey == 'X' || wVKey == 'C')
    {
        if (hItem == NULL || hItem == TreeView_GetRoot(g_hWndTree))
            return;

        TreeClearClipboardMark();      // removes any pending mark before

        pszPath = GetTreeItemPath(hItem);
        if (pszPath == NULL)
            return;

        g_treeClipboardPath = pszPath;
        g_treeClipboardCut = (wVKey == 'X');
        g_treeCutPending = g_treeClipboardCut;

        if (g_treeClipboardCut)
            TreeSetCutMark(g_treeClipboardPath.c_str(), TRUE);
        return;
    }

    if (wVKey == 'V')
    {
        WCHAR szDir[MAX_FILE_PATH];

        if (g_treeClipboardPath.empty())
            return;
        if (!GetTreeTargetDirectory(hItem, szDir, ARRAYSIZE(szDir)))
            return;

        TreeCopyOrMoveItem(g_treeClipboardPath.c_str(), szDir, g_treeClipboardCut);
        return;
    }
}

// Undo the last file operation done in the tree (only one, the most recent).
// Registered by the tree operations and consumed by Ctrl+Z with focus on the tree.
struct TreeUndoEntry
{
    TreeUndoKind kind;
    std::wstring pathSrc;   // operation source (RENAME/MOVE: original path)
    std::wstring pathDst;   // destination (RENAME/MOVE); empty for COPY/CREATE/DELETE
    FILETIME     time;
};

static TreeUndoEntry g_treeUndo = {};

static void TreeUndoRecord(TreeUndoKind kind, LPCWSTR lpSrc, LPCWSTR lpDst)
{
    g_treeUndo.kind = kind;
    g_treeUndo.pathSrc = (lpSrc != NULL) ? lpSrc : L"";
    g_treeUndo.pathDst = (lpDst != NULL) ? lpDst : L"";
    GetSystemTimeAsFileTime(&g_treeUndo.time);
}

static void TreeUndoClear(void)
{
    g_treeUndo.kind = TREE_UNDO_NONE;
    g_treeUndo.pathSrc.clear();
    g_treeUndo.pathDst.clear();
    g_treeUndo.time = {};
}

static void TreeUndoFailed(void)
{
    WCHAR szMsg[128];

    LoadStringResource(IDS_TREE_UNDO_FAILED, szMsg, ARRAYSIZE(szMsg));
    MessageBoxW(g_hWndMain, szMsg, NOTBAD_NAME, MB_OK | MB_ICONWARNING);
    TreeRestoreFocus();
}

void TreeSelectItemByPath(LPCWSTR lpPath)
{
    HTREEITEM hItem;

    if (g_hWndTree == NULL || lpPath == NULL)
        return;

    hItem = FindTreeItemByPath(TreeView_GetRoot(g_hWndTree), lpPath);
    if (hItem != NULL)
    {
        TreeView_SelectItem(g_hWndTree, hItem);
        TreeView_EnsureVisible(g_hWndTree, hItem);
    }
}

// Closes open documents whose path is inside lpPath. Returns FALSE when the user
// cancels saving some document (the operation that would delete the file must be
// aborted); TRUE otherwise.
static BOOL TreeCloseDocsUnderPath(LPCWSTR lpPath)
{
    size_t i = 0;

    while (i < g_documents.size())
    {
        Document* pDoc = g_documents[i];

        if (pDoc->bHasPath && TreePathMatchesOrContains(lpPath, pDoc->szFilePath))
        {
            if (!DocClose(pDoc))
                return FALSE;
            i = 0;
        }
        else
        {
            ++i;
        }
    }

    return TRUE;
}

// Finds in the Recycle Bin the item whose source folder matches lpDir and whose
// name (tolerant of the hidden extension) matches lpName; among the candidates,
// prefers the most recently deleted. Returns the item pidl (to be freed with
// CoTaskMemFree) or NULL.
static PITEMID_CHILD TreeFindBinItem(IShellFolder2* psf, LPCWSTR lpDir, LPCWSTR lpName)
{
    IEnumIDList* penum = NULL;
    PITEMID_CHILD pidlBest = NULL;
    LARGE_INTEGER ftBest = {};
    BOOL hasBestDate = FALSE;
    size_t dirLen;

    if (FAILED(psf->EnumObjects(NULL, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &penum)) ||
        penum == NULL)
        return NULL;

    dirLen = lstrlenW(lpDir);

    while (TRUE)
    {
        PITEMID_CHILD pidl = NULL;
        WCHAR szDisplaced[MAX_FILE_PATH] = {};
        WCHAR szBinName[MAX_PATH] = {};
        VARIANT vtFrom = {};
        VARIANT vtDate = {};
        BOOL dirOk = FALSE;
        BOOL nameOk = FALSE;
        const SHCOLUMNID scidFrom = { PSGUID_DISPLACED, PID_DISPLACED_FROM };
        const SHCOLUMNID scidDate = { PSGUID_DISPLACED, PID_DISPLACED_DATE };

        if (penum->Next(1, &pidl, NULL) != S_OK || pidl == NULL)
            break;

        VariantInit(&vtFrom);
        VariantInit(&vtDate);

        // Source folder of the deleted item (or the full path, tolerated).
        if (SUCCEEDED(psf->GetDetailsEx(pidl, &scidFrom, &vtFrom)) &&
            SUCCEEDED(VariantChangeType(&vtFrom, &vtFrom, 0, VT_BSTR)) &&
            vtFrom.bstrVal != NULL)
        {
            StringCchCopyW(szDisplaced, ARRAYSIZE(szDisplaced), vtFrom.bstrVal);
            size_t rawLen = lstrlenW(szDisplaced);

            while (rawLen > 0 && (szDisplaced[rawLen - 1] == L'\\' || szDisplaced[rawLen - 1] == L'/'))
                szDisplaced[--rawLen] = L'\0';

            // The column may contain the full path; if it ends with our
            // name, the source folder is the path's directory.
            LPCWSTR lpNameFromCol = PathFindFileNameW(szDisplaced);
            if (lpNameFromCol != NULL && lstrcmpiW(lpNameFromCol, lpName) == 0)
                PathRemoveFileSpecW(szDisplaced);
        }
        {
            size_t dsLen = lstrlenW(szDisplaced);
            dirOk = (dirLen == dsLen) && _wcsnicmp(lpDir, szDisplaced, dirLen) == 0;
        }
        VariantClear(&vtFrom);

        // Name as it appears in the Recycle Bin (may omit the hidden extension).
        if (dirOk)
        {
            STRRET sr = {};

            if (SUCCEEDED(psf->GetDisplayNameOf(pidl, SHGDN_INFOLDER, &sr)) &&
                SUCCEEDED(StrRetToBufW(&sr, pidl, szBinName, ARRAYSIZE(szBinName))))
            {
                if (lstrcmpiW(szBinName, lpName) == 0)
                    nameOk = TRUE;
                else
                {
                    LPCWSTR lpExt = PathFindExtensionW(lpName);

                    if (lpExt != NULL && lpExt[0] != L'\0')
                    {
                        size_t baseLen = (size_t)(lstrlenW(lpName) - lstrlenW(lpExt));

                        if (_wcsnicmp(szBinName, lpName, baseLen) == 0 &&
                            szBinName[baseLen] == L'\0')
                        {
                            nameOk = TRUE;
                        }
                    }
                }
            }
        }

        if (dirOk && nameOk)
        {
            LARGE_INTEGER ftCand;
            BOOL hasDate = FALSE;

            ftCand.QuadPart = 0;
            if (SUCCEEDED(psf->GetDetailsEx(pidl, &scidDate, &vtDate)) &&
                SUCCEEDED(VariantChangeType(&vtDate, &vtDate, 0, VT_DATE)))
            {
                // VT_DATE (days since 1899-12-30) -> approximate FILETIME
                double days = vtDate.date;
                ftCand.QuadPart = (LONGLONG)((days + 109205.0) * 86400.0 * 10000000.0);
                hasDate = TRUE;
            }

            if (pidlBest == NULL)
            {
                pidlBest = pidl;
                ftBest = ftCand;
                hasBestDate = hasDate;
                pidl = NULL;
            }
            else if (hasDate && (!hasBestDate || ftCand.QuadPart >= ftBest.QuadPart))
            {
                CoTaskMemFree(pidlBest);
                pidlBest = pidl;
                ftBest = ftCand;
                hasBestDate = TRUE;
                pidl = NULL;
            }
        }
        VariantClear(&vtDate);

        if (pidl != NULL)
            CoTaskMemFree(pidl);
    }

    penum->Release();
    return pidlBest;
}

// Undoes a deletion: restores from the Recycle Bin the most recently deleted item.
static BOOL TreeUndoDeleteRestore(void)
{
    WCHAR szDir[MAX_FILE_PATH];
    WCHAR szName[MAX_PATH];
    LPCWSTR lpName;
    PIDLIST_ABSOLUTE pidlBin = NULL;
    IShellFolder2* psf = NULL;
    PITEMID_CHILD pidlItem = NULL;
    IShellItem* binItem = NULL;
    IShellItem* destFolder = NULL;
    IFileOperation* pOp = NULL;
    BOOL ok = FALSE;
    HRESULT hr;

    if (g_treeUndo.pathSrc.empty())
        return FALSE;

    lpName = PathFindFileNameW(g_treeUndo.pathSrc.c_str());
    if (lpName == NULL || lpName[0] == L'\0')
        return FALSE;
    StringCchCopyW(szName, ARRAYSIZE(szName), lpName);

    StringCchCopyW(szDir, ARRAYSIZE(szDir), g_treeUndo.pathSrc.c_str());
    PathRemoveFileSpecW(szDir);

    if (GetFileAttributesW(szDir) == INVALID_FILE_ATTRIBUTES ||
        (GetFileAttributesW(szDir) & FILE_ATTRIBUTE_DIRECTORY) == 0)
        return FALSE;   // the source folder no longer exists

    if (GetFileAttributesW(g_treeUndo.pathSrc.c_str()) != INVALID_FILE_ATTRIBUTES)
        return FALSE;   // something reappeared at the original path; do not overwrite

    hr = SHGetSpecialFolderLocation(NULL, CSIDL_BITBUCKET, &pidlBin);
    if (FAILED(hr) || pidlBin == NULL)
        goto cleanup;

    {
        IShellFolder* psfDesktop = NULL;

        hr = SHGetDesktopFolder(&psfDesktop);
        if (FAILED(hr) || psfDesktop == NULL)
            goto cleanup;
        hr = psfDesktop->BindToObject(pidlBin, NULL, IID_PPV_ARGS(&psf));
        psfDesktop->Release();
        if (FAILED(hr) || psf == NULL)
            goto cleanup;
    }

    pidlItem = TreeFindBinItem(psf, szDir, szName);
    if (pidlItem == NULL)
        goto cleanup;

    {
        PIDLIST_ABSOLUTE pidlAbs = ILCombine(pidlBin, pidlItem);

        if (pidlAbs != NULL)
        {
            hr = SHCreateItemFromIDList(pidlAbs, IID_PPV_ARGS(&binItem));
            ILFree(pidlAbs);
        }
        else
        {
            hr = E_OUTOFMEMORY;
        }
    }
    if (FAILED(hr) || binItem == NULL)
        goto cleanup;

    hr = SHCreateItemFromParsingName(szDir, NULL, IID_PPV_ARGS(&destFolder));
    if (FAILED(hr) || destFolder == NULL)
        goto cleanup;

    hr = CoCreateInstance(CLSID_FileOperation, NULL, CLSCTX_ALL,
                          IID_PPV_ARGS(&pOp));
    if (FAILED(hr) || pOp == NULL)
        goto cleanup;

    pOp->SetOperationFlags(FOF_NO_UI | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI);

    hr = pOp->MoveItem(binItem, destFolder, szName, NULL);
    if (FAILED(hr))
        goto cleanup;

    hr = pOp->PerformOperations();
    if (FAILED(hr))
        goto cleanup;

    {
        BOOL aborted = FALSE;

        pOp->GetAnyOperationsAborted(&aborted);
        if (aborted)
            goto cleanup;
    }

    RefreshFileTree();
    TreeSelectItemByPath(g_treeUndo.pathSrc.c_str());
    TreeRestoreFocus();
    ok = TRUE;

cleanup:
    if (pOp != NULL)
        pOp->Release();
    if (destFolder != NULL)
        destFolder->Release();
    if (binItem != NULL)
        binItem->Release();
    if (pidlItem != NULL)
        CoTaskMemFree(pidlItem);
    if (psf != NULL)
        psf->Release();
    if (pidlBin != NULL)
        CoTaskMemFree(pidlBin);
    return ok;
}

// Undoes delete/copy/create by sending the generated item to the Recycle Bin; it
// does not ask for confirmation again - confirmation for the undone operation was
// already given.
static BOOL TreeUndoRecycleCreated(LPCWSTR lpPath)
{
    WCHAR szFrom[MAX_FILE_PATH + 2] = {};
    SHFILEOPSTRUCTW op = {};

    if (lpPath == NULL)
        return FALSE;
    if (lstrlenW(lpPath) >= MAX_FILE_PATH + 1)
        return FALSE;
    if (GetFileAttributesW(lpPath) == INVALID_FILE_ATTRIBUTES)
        return FALSE;

    if (!TreeCloseDocsUnderPath(lpPath))
        return FALSE;

    StringCchCopyW(szFrom, ARRAYSIZE(szFrom) - 1, lpPath);

    op.hwnd = g_hWndMain;
    op.wFunc = FO_DELETE;
    op.pFrom = szFrom;
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;

    if (SHFileOperationW(&op) != 0 || op.fAnyOperationsAborted)
        return FALSE;

    RefreshFileTree();
    TreeRestoreFocus();
    return TRUE;
}

// Undoes rename/move: moves pathDst back to pathSrc.
static BOOL TreeUndoRenameOrMove(void)
{
    WCHAR szDir[MAX_FILE_PATH];
    BOOL isDir;

    if (g_treeUndo.pathSrc.empty() || g_treeUndo.pathDst.empty())
        return FALSE;
    if (GetFileAttributesW(g_treeUndo.pathDst.c_str()) == INVALID_FILE_ATTRIBUTES)
        return FALSE;
    if (GetFileAttributesW(g_treeUndo.pathSrc.c_str()) != INVALID_FILE_ATTRIBUTES)
        return FALSE;

    StringCchCopyW(szDir, ARRAYSIZE(szDir), g_treeUndo.pathSrc.c_str());
    PathRemoveFileSpecW(szDir);
    if (GetFileAttributesW(szDir) == INVALID_FILE_ATTRIBUTES)
        return FALSE;

    // MOVEFILE_COPY_ALLOWED covers different volumes.
    if (!MoveFileExW(g_treeUndo.pathDst.c_str(), g_treeUndo.pathSrc.c_str(),
                     MOVEFILE_COPY_ALLOWED))
        return FALSE;

    isDir = PathIsDirectoryW(g_treeUndo.pathSrc.c_str());
    TreeUpdateOpenDocsRenamed(g_treeUndo.pathDst.c_str(), g_treeUndo.pathSrc.c_str(), isDir);

    if (g_treeClipboardCut && !g_treeClipboardPath.empty() &&
        lstrcmpiW(g_treeClipboardPath.c_str(), g_treeUndo.pathDst.c_str()) == 0)
        g_treeClipboardPath = g_treeUndo.pathSrc;

    RefreshFileTree();
    TreeSelectItemByPath(g_treeUndo.pathSrc.c_str());
    TreeRestoreFocus();
    return TRUE;
}

// Ctrl+Z with focus on the tree: asks whether to undo the last file operation in
// the tree and executes it. Returns TRUE when the key was consumed; FALSE when
// there is no recorded operation (lets Ctrl+Z go to the editor).
BOOL TreeUndoLastOperation(void)
{
    WCHAR szMsg[MAX_FILE_PATH + 512];
    WCHAR szFormat[256];
    UINT idsFormat;
    BOOL ok = FALSE;
    int result;

    if (g_hWndTree == NULL || g_treeUndo.kind == TREE_UNDO_NONE)
        return FALSE;

    switch (g_treeUndo.kind)
    {
    case TREE_UNDO_RENAME: idsFormat = IDS_TREE_UNDO_RENAME; break;
    case TREE_UNDO_MOVE:   idsFormat = IDS_TREE_UNDO_MOVE;   break;
    case TREE_UNDO_COPY:   idsFormat = IDS_TREE_UNDO_COPY;   break;
    case TREE_UNDO_CREATE: idsFormat = IDS_TREE_UNDO_CREATE; break;
    case TREE_UNDO_DELETE: idsFormat = IDS_TREE_UNDO_DELETE; break;
    default: return FALSE;
    }

    LoadStringResource(idsFormat, szFormat, ARRAYSIZE(szFormat));

    switch (g_treeUndo.kind)
    {
    case TREE_UNDO_RENAME:
    case TREE_UNDO_MOVE:
        StringCchPrintfW(szMsg, ARRAYSIZE(szMsg), szFormat,
                         PathFindFileNameW(g_treeUndo.pathSrc.c_str()),
                         g_treeUndo.pathDst.c_str());
        break;
    default:
        StringCchPrintfW(szMsg, ARRAYSIZE(szMsg), szFormat,
                         PathFindFileNameW(g_treeUndo.pathSrc.c_str()));
        break;
    }

    result = MessageBoxW(g_hWndMain, szMsg, NOTBAD_NAME,
                         MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2);
    TreeRestoreFocus();
    if (result != IDYES)
        return TRUE;

    switch (g_treeUndo.kind)
    {
    case TREE_UNDO_RENAME:
    case TREE_UNDO_MOVE:   ok = TreeUndoRenameOrMove(); break;
    case TREE_UNDO_COPY:
    case TREE_UNDO_CREATE: ok = TreeUndoRecycleCreated(g_treeUndo.pathSrc.c_str()); break;
    case TREE_UNDO_DELETE: ok = TreeUndoDeleteRestore(); break;
    }

    if (!ok)
        TreeUndoFailed();
    else
        TreeUndoClear();

    return TRUE;
}

// Delete with focus on the tree: confirms and moves to the Recycle Bin, storing a
// neighbor to restore focus.
BOOL TreeDeleteSelected(void)
{
    HTREEITEM hItem;
    HTREEITEM hSiblingItem;
    WCHAR* pszPath;
    WCHAR szPath[MAX_FILE_PATH];
    WCHAR szName[MAX_PATH];
    WCHAR szMsg[MAX_FILE_PATH + 512];
    WCHAR szFormat[256];
    WCHAR szSiblingPath[MAX_FILE_PATH] = L"";
    SHFILEOPSTRUCTW op = {};
    WCHAR szFrom[MAX_FILE_PATH + 2] = {};
    int result;

    if (g_hWndTree == NULL)
        return FALSE;

    hItem = TreeView_GetSelection(g_hWndTree);
    if (hItem == NULL || hItem == TreeView_GetRoot(g_hWndTree))
        return FALSE;

    pszPath = GetTreeItemPath(hItem);
    if (pszPath == NULL)
        return FALSE;
    StringCchCopyW(szPath, ARRAYSIZE(szPath), pszPath);

    // Neighbor to store to restore focus later.
    hSiblingItem = TreeView_GetNextSibling(g_hWndTree, hItem);
    if (hSiblingItem == NULL)
        hSiblingItem = TreeView_GetPrevSibling(g_hWndTree, hItem);
    if (hSiblingItem != NULL)
    {
        WCHAR* pszSibling = GetTreeItemPath(hSiblingItem);
        if (pszSibling != NULL)
            StringCchCopyW(szSiblingPath, ARRAYSIZE(szSiblingPath), pszSibling);
    }

    // Localized confirmation.
    {
        LPCWSTR lpName = PathFindFileNameW(szPath);

        StringCchCopyW(szName, ARRAYSIZE(szName),
                       (lpName != NULL && lpName[0] != L'\0') ? lpName : szPath);
        LoadStringResource(IDS_TREE_RECYCLE, szFormat, ARRAYSIZE(szFormat));
        StringCchPrintfW(szMsg, ARRAYSIZE(szMsg), szFormat, szName);
    }

    result = MessageBoxW(g_hWndMain, szMsg, NOTBAD_NAME,
                         MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2);
    TreeRestoreFocus();
    if (result != IDYES)
        return TRUE;   // consumed without doing anything

    if (!TreeCloseDocsUnderPath(szPath))
    {
        TreeRestoreFocus();
        return TRUE;   // the user cancelled saving: abort the deletion
    }

    StringCchCopyW(szFrom, ARRAYSIZE(szFrom) - 1, szPath);
    op.hwnd = g_hWndMain;
    op.wFunc = FO_DELETE;
    op.pFrom = szFrom;
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;

    if (SHFileOperationW(&op) != 0 || op.fAnyOperationsAborted)
    {
        TreeUndoFailed();
        return TRUE;
    }

    TreeUndoRecord(TREE_UNDO_DELETE, szPath, NULL);

    if (g_treeClipboardCut && !g_treeClipboardPath.empty() &&
        TreePathMatchesOrContains(szPath, g_treeClipboardPath.c_str()))
    {
        TreeClearClipboardMark();
    }

    RefreshFileTree();

    // Focus on the previously stored neighbor.
    if (szSiblingPath[0] != L'\0')
        TreeSelectItemByPath(szSiblingPath);

    TreeRestoreFocus();
    return TRUE;
}

// ===========================================================================
// File Tree - drag/drop, handlers and shortcuts.
// ===========================================================================

// Message posted by TVN_BEGINLABELEDITW: the TreeView selects the whole label
// after this event and it would erase the selection we made; here the base-name
// selection (without the extension) is reapplied when the control is stable.
static UINT GetLabelSelectBaseMessage(void)
{
    static UINT s_msg = 0;

    if (s_msg == 0)
        s_msg = RegisterWindowMessageW(L"Notbad.LabelSelectBase");
    return s_msg;
}

static void TreeItemDragEnd(void)
{
    if (g_hTreeDragImage != NULL)
    {
        ImageList_DragLeave(g_hWndTree);
        ImageList_EndDrag();
        ImageList_Destroy(g_hTreeDragImage);
        g_hTreeDragImage = NULL;
    }
    if (g_hWndTree != NULL)
    {
        TreeView_SelectDropTarget(g_hWndTree, NULL);

        // The TreeView double buffering combined with the drag image (ImageList)
        // leaves artifacts on the labels under the image. It is turned off during
        // the drag and restored here.
        SendMessageW(g_hWndTree, TVM_SETEXTENDEDSTYLE,
                     TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);
        InvalidateRect(g_hWndTree, NULL, TRUE);
    }
    g_bTreeItemDrag = FALSE;
    g_bTreeDragDropItem = NULL;
    g_treeItemDragSrc.clear();
    ReleaseCapture();   // fires WM_CAPTURECHANGED (idempotent)
}

// Valid target when dropping does something useful: the destination folder is the
// item's folder (or the parent folder, if it is a file) and, for move, the
// destination is neither the current location nor a subfolder of the source.
static BOOL TreeDropTargetIsValid(HTREEITEM hTarget, LPCWSTR lpSrcPath, BOOL bMove)
{
    WCHAR szDir[MAX_FILE_PATH];
    WCHAR szSrcDir[MAX_FILE_PATH];

    if (hTarget == NULL || lpSrcPath == NULL)
        return FALSE;
    if (!GetTreeTargetDirectory(hTarget, szDir, ARRAYSIZE(szDir)))
        return FALSE;
    if (!bMove)
        return TRUE;

    StringCchCopyW(szSrcDir, ARRAYSIZE(szSrcDir), lpSrcPath);
    PathRemoveFileSpecW(szSrcDir);
    if (lstrcmpiW(szSrcDir, szDir) == 0)
        return FALSE;                       // no-op: already here
    if (TreePathMatchesOrContains(lpSrcPath, szDir))
        return FALSE;                       // inside itself
    return TRUE;
}

// Ctrl+X/C/V with focus on the tree: our global accelerators (editor IDM_CUT/COPY/
// PASTE) consume the keys before the tree sees them; so these keys are routed here
// in the message loop, with the tree visible and focused, before
// TranslateAcceleratorW.
BOOL HandleTreeAccelerator(MSG* pMsg)
{
    HTREEITEM hSel;
    BOOL bCtrl;

    if (pMsg == NULL || g_hWndTree == NULL)
        return FALSE;

    // ESC during an item drag cancels the operation. The mouse capture is on the
    // main window, so the key may not reach the tree.
    if (g_bTreeItemDrag &&
        (pMsg->message == WM_KEYDOWN || pMsg->message == WM_SYSKEYDOWN) &&
        pMsg->wParam == VK_ESCAPE)
    {
        TreeItemDragEnd();
        return TRUE;
    }

    if (!IsWindowVisible(g_hWndTree))
        return FALSE;
    if (GetFocus() != g_hWndTree)
        return FALSE;
    if (pMsg->message != WM_KEYDOWN && pMsg->message != WM_SYSKEYDOWN)
        return FALSE;
    if (TreeView_GetEditControl(g_hWndTree) != NULL)
        return FALSE;   // during rename, the text field acts on its own

    bCtrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (!bCtrl)
        return FALSE;

    switch (pMsg->wParam)
    {
    case 'N':
        if ((GetKeyState(VK_SHIFT) & 0x8000) != 0)
        {
            TreeCreateNewFolder();
            return TRUE;
        }
        return FALSE;    // normal Ctrl+N: the IDM_NEW accelerator routes by focus
    case 'C':
    case 'X':
        hSel = TreeView_GetSelection(g_hWndTree);
        if (hSel == NULL || hSel == TreeView_GetRoot(g_hWndTree))
            return FALSE;
        HandleTreeClipboardKey(hSel, (WCHAR)pMsg->wParam);
        return TRUE;

    case 'V':
        if (g_treeClipboardPath.empty())
            return FALSE;    // nothing cut/copied in the tree: let the editor paste
        hSel = TreeView_GetSelection(g_hWndTree);
        HandleTreeClipboardKey(hSel, 'V');
        return TRUE;

    case 'Z':
        return TreeUndoLastOperation();
    }

    return FALSE;
}

static BOOL NbHandleTreeCommand(HWND hWnd, UINT id)
{
    switch (id)
    {
    case IDM_NEW:
        if (GetFocus() == g_hWndTree)
        {
            TreeCreateNewFile();
            return TRUE;
        }
        return FALSE;    // outside the tree: the base treats it as a new document

    case IDM_OPENFOLDER:
        OpenFolderDialog(hWnd);
        return TRUE;

    case IDM_TREE:
        ToggleFileTree();
        return TRUE;

    case IDM_FOCUS_TREE:
        if (g_hWndTree != NULL && IsWindowVisible(g_hWndTree))
            SetFocus(g_hWndTree);
        return TRUE;

    case IDM_FOCUS_EDIT:
        if (g_hWndEdit != NULL)
            SetFocus(g_hWndEdit);
        return TRUE;
    }

    return FALSE;
}

static BOOL NbHandleTabCommand(UINT id)
{
    switch (id)
    {
    case IDM_CLOSETAB:
        DocClose(g_pActiveDoc);
        return TRUE;

    case IDM_NEXT_TAB:
        DocCycle(1);
        return TRUE;

    case IDM_PREV_TAB:
        DocCycle(-1);
        return TRUE;
    }

    return FALSE;
}

static BOOL NbHandleTreeNotify(HWND hWnd, NMHDR* hdr, LPARAM lParam, LRESULT* pResult)
{
    if (hdr->code == TVN_ITEMEXPANDINGW)
    {
        NMTREEVIEWW* pnm = (NMTREEVIEWW*)lParam;

        if (pnm->action == TVE_EXPAND &&
            TreeView_GetChild(g_hWndTree, pnm->itemNew.hItem) == NULL)
        {
            WCHAR* pszPath = GetTreeItemPath(pnm->itemNew.hItem);
            if (pszPath != NULL)
                PopulateTreeItem(pnm->itemNew.hItem, pszPath);
        }
        *pResult = 0;
        return TRUE;
    }

    if (hdr->code == TVN_BEGINLABELEDITW)
    {
        BOOL cancel = HandleTreeBeginLabelEdit((NMTVDISPINFOW*)lParam);
        if (!cancel)
            PostMessageW(hWnd, GetLabelSelectBaseMessage(), 0, 0);
        *pResult = cancel ? 1 : 0;
        return TRUE;
    }

    if (hdr->code == TVN_ENDLABELEDITW)
    {
        // FALSE: the TreeView does not rewrite the label over the items
        // rebuilt by the deferred message.
        BOOL bAccepted = HandleTreeEndLabelEdit((NMTVDISPINFOW*)lParam);
        *pResult = bAccepted ? TRUE : FALSE;
        return TRUE;
    }

    if (hdr->code == TVN_BEGINDRAGW)
    {
        NMTREEVIEWW* pnm = (NMTREEVIEWW*)lParam;
        HTREEITEM hItem = pnm->itemNew.hItem;
        WCHAR* pszPath = GetTreeItemPath(hItem);
        POINT pt;

        if (pszPath == NULL)
        {
            *pResult = 0;
            return TRUE;
        }
        if (hItem == TreeView_GetRoot(g_hWndTree))
        {
            *pResult = 0;
            return TRUE;   // the root is not draggable
        }
        if (TreeView_GetEditControl(g_hWndTree) != NULL)
        {
            *pResult = 0;
            return TRUE;   // no drag during rename
        }

        g_treeItemDragSrc = pszPath;
        g_bTreeItemDrag = TRUE;
        g_bTreeDragDropItem = NULL;

        GetCursorPos(&pt);
        ScreenToClient(g_hWndTree, &pt);

        g_hTreeDragImage = TreeView_CreateDragImage(g_hWndTree, hItem);
        if (g_hTreeDragImage != NULL)
        {
            RECT rcItem;
            int hotX = 0;
            int hotY = 0;

            // Hotspot at the point where the item was grabbed, so the image does
            // not "jump" to the cursor corner.
            if (TreeView_GetItemRect(g_hWndTree, hItem, &rcItem, TRUE))
            {
                hotX = pt.x - rcItem.left;
                hotY = pt.y - rcItem.top;
            }

            // Turns off double buffering while the drag image is on screen (see
            // TreeItemDragEnd).
            SendMessageW(g_hWndTree, TVM_SETEXTENDEDSTYLE, TVS_EX_DOUBLEBUFFER, 0);

            ImageList_BeginDrag(g_hTreeDragImage, 0, hotX, hotY);
            ImageList_DragEnter(g_hWndTree, pt.x, pt.y);
            ImageList_DragShowNolock(TRUE);
        }
        SetCapture(hWnd);
        *pResult = 0;
        return TRUE;
    }

    if (hdr->code == TVN_KEYDOWN)
    {
        NMTVKEYDOWN* ptvkd = (NMTVKEYDOWN*)lParam;

        if (ptvkd != NULL)
        {
            HTREEITEM hSel = TreeView_GetSelection(g_hWndTree);

            if (ptvkd->wVKey == VK_F2 &&
                TreeView_GetEditControl(g_hWndTree) == NULL)
                TreeBeginRename(hSel);
            else if (ptvkd->wVKey == VK_ESCAPE)
            {
                if (g_bTreeItemDrag)
                {
                    TreeItemDragEnd();
                    *pResult = 0;
                    return TRUE;
                }
            }
            else if (ptvkd->wVKey == VK_DELETE)
                TreeDeleteSelected();
            else if (ptvkd->wVKey == 'X' || ptvkd->wVKey == 'C' ||
                     ptvkd->wVKey == 'V')
                HandleTreeClipboardKey(hSel, ptvkd->wVKey);
        }
        *pResult = 0;
        return TRUE;
    }

    if (hdr->code == NM_RETURN)
    {
        // ENTER on a file opens it in a new tab (or focuses the tab). Returning
        // TRUE prevents the tree's default processing, which has nothing to do with
        // a file and triggers the wrong-key beep.
        HTREEITEM hSel = TreeView_GetSelection(g_hWndTree);
        WCHAR* pszPath = (hSel != NULL) ? GetTreeItemPath(hSel) : NULL;

        if (pszPath != NULL && !PathIsDirectoryW(pszPath))
        {
            OpenPathFromTree(pszPath);
            *pResult = TRUE;
            return TRUE;
        }
        // on a folder: the tree default (expand/collapse)
        *pResult = 0;
        return TRUE;
    }

    if (hdr->code == NM_DBLCLK)
    {
        WCHAR* pszPath = GetTreeItemPath(TreeView_GetSelection(g_hWndTree));
        if (pszPath != NULL)
            OpenPathFromTree(pszPath);
        *pResult = 0;
        return TRUE;
    }

    return FALSE;
}

// ===========================================================================
// Tab bar: close button on each tab and reordering by drag.
// ===========================================================================
#define TAB_CLOSE_SIZE    14
#define TAB_CLOSE_MARGIN  5

static WCHAR g_szTabPad[16] = L"    ";
static int   g_tabHotClose   = -1;
static int   g_tabPressClose = -1;
static int   g_tabDragIndex  = -1;
static BOOL  g_tabDragging   = FALSE;
static BOOL  g_tabTracking   = FALSE;
static POINT g_tabDownPt     = {};

int NbTabsHeight(void)
{
    RECT rc;

    if (g_hWndTabs == NULL)
        return 0;

    if (TabCtrl_GetItemCount(g_hWndTabs) > 0 &&
        TabCtrl_GetItemRect(g_hWndTabs, 0, &rc))
    {
        return rc.bottom + 4;
    }

    return 24;
}

static int TabScale(int value)
{
    static int s_dpi = 0;

    if (s_dpi == 0)
    {
        HDC hdc = GetDC(NULL);
        s_dpi = hdc != NULL ? GetDeviceCaps(hdc, LOGPIXELSX) : 96;
        if (hdc != NULL)
            ReleaseDC(NULL, hdc);
        if (s_dpi <= 0)
            s_dpi = 96;
    }
    return MulDiv(value, s_dpi, 96);
}

// Calculates how many spaces to add to the title to reserve the button.
void NbTabsUpdatePadding(void)
{
    HDC hdc = g_hWndTabs != NULL ? GetDC(g_hWndTabs) : NULL;
    int need = TabScale(TAB_CLOSE_SIZE + TAB_CLOSE_MARGIN + 3);
    int n = 4;
    int i;

    if (hdc != NULL)
    {
        HGDIOBJ oldFont = SelectObject(hdc, g_hFontMenu != NULL ? (HGDIOBJ)g_hFontMenu
                                                                : (HGDIOBJ)g_hFontStatus);
        SIZE size = {};

        if (GetTextExtentPoint32W(hdc, L" ", 1, &size) && size.cx > 0)
            n = (need + size.cx - 1) / size.cx;

        SelectObject(hdc, oldFont);
        ReleaseDC(g_hWndTabs, hdc);
    }

    if (n < 1)
        n = 1;
    if (n > (int)ARRAYSIZE(g_szTabPad) - 1)
        n = (int)ARRAYSIZE(g_szTabPad) - 1;

    for (i = 0; i < n; ++i)
        g_szTabPad[i] = L' ';
    g_szTabPad[n] = L'\0';
}

LPCWSTR TabGetClosePadding(void)
{
    return g_szTabPad;
}

void NbTabsClearHot(void)
{
    g_tabHotClose = -1;
}

void NbTabsApplyFont(void)
{
    size_t k;

    if (g_hWndTabs == NULL)
        return;

    SendMessageW(g_hWndTabs, WM_SETFONT, (WPARAM)g_hFontMenu, TRUE);
    NbTabsUpdatePadding();
    for (k = 0; k < g_documents.size(); ++k)
        DocUpdateTabTitle(g_documents[k]);
}

static BOOL TabGetCloseRect(HWND hTabs, int index, RECT* prc)
{
    RECT ri;
    int size = TabScale(TAB_CLOSE_SIZE);

    if (!TabCtrl_GetItemRect(hTabs, index, &ri))
        return FALSE;

    prc->right  = ri.right - TabScale(TAB_CLOSE_MARGIN);
    prc->left   = prc->right - size;
    prc->top    = ri.top + ((ri.bottom - ri.top) - size) / 2 + TabScale(2);
    prc->bottom = prc->top + size;
    return TRUE;
}

static int TabHitClose(HWND hTabs, POINT pt)
{
    TCHITTESTINFO hti = {};
    RECT rc;
    int index;

    hti.pt = pt;
    index = TabCtrl_HitTest(hTabs, &hti);
    if (index >= 0 && TabGetCloseRect(hTabs, index, &rc) && PtInRect(&rc, pt))
        return index;

    return -1;
}

static void TabInvalidateClose(HWND hTabs, int index)
{
    RECT rc;

    if (index >= 0 && TabGetCloseRect(hTabs, index, &rc))
    {
        InflateRect(&rc, 1, 1);
        InvalidateRect(hTabs, &rc, FALSE);
    }
}

static void TabSetHot(HWND hTabs, int index)
{
    if (index == g_tabHotClose)
        return;

    TabInvalidateClose(hTabs, g_tabHotClose);
    g_tabHotClose = index;
    TabInvalidateClose(hTabs, g_tabHotClose);
}

static void TabDrawClose(HWND hTabs, HDC hdc, int index, const RECT* prc)
{
    BOOL selected = (TabCtrl_GetCurSel(hTabs) == index);
    BOOL hot      = (g_tabHotClose == index);
    BOOL pressed  = hot && (g_tabPressClose == index);
    int  inset    = TabScale(4);
    int  d;
    HPEN pen;
    HGDIOBJ oldPen;

    if (hot || pressed)
    {
        HBRUSH hbr = CreateSolidBrush(pressed ? RGB(190, 190, 190) : RGB(222, 222, 222));
        FillRect(hdc, prc, hbr);
        DeleteObject(hbr);
    }

    pen = CreatePen(PS_SOLID, 1,
                    GetSysColor((selected || hot) ? COLOR_WINDOWTEXT : COLOR_GRAYTEXT));
    oldPen = SelectObject(hdc, pen);

    for (d = 0; d < 2; ++d)
    {
        MoveToEx(hdc, prc->left + inset + d, prc->top + inset, NULL);
        LineTo(hdc, prc->right - inset + d, prc->bottom - inset);
        MoveToEx(hdc, prc->left + inset + d, prc->bottom - inset - 1, NULL);
        LineTo(hdc, prc->right - inset + d, prc->top + inset - 1);
    }

    SelectObject(hdc, oldPen);
    DeleteObject(pen);
}

static void TabDrawAllClose(HWND hTabs, HDC hdc)
{
    RECT rcClient, rcUpDown = {}, rc, rcTmp;
    HWND hUpDown;
    BOOL hasUpDown = FALSE;
    int count = TabCtrl_GetItemCount(hTabs);
    int i;

    GetClientRect(hTabs, &rcClient);

    // When tabs exceed the width, the control shows scroll arrows; do not draw
    // the button over them.
    hUpDown = FindWindowExW(hTabs, NULL, L"msctls_updown32", NULL);
    if (hUpDown != NULL && IsWindowVisible(hUpDown))
    {
        GetWindowRect(hUpDown, &rcUpDown);
        MapWindowPoints(NULL, hTabs, (POINT*)&rcUpDown, 2);
        hasUpDown = TRUE;
    }

    for (i = 0; i < count; ++i)
    {
        if (!TabGetCloseRect(hTabs, i, &rc))
            continue;
        if (rc.left < rcClient.left || rc.right > rcClient.right)
            continue;
        if (hasUpDown && IntersectRect(&rcTmp, &rc, &rcUpDown))
            continue;

        TabDrawClose(hTabs, hdc, i, &rc);
    }
}

// Reorders while the button is held: swaps positions with the tab under the
// cursor as soon as the cursor reaches the area the dragged tab would occupy.
static void TabDragTo(HWND hTabs, POINT pt)
{
    TCHITTESTINFO hti = {};
    RECT rcTarget, rcDrag;
    int count = TabCtrl_GetItemCount(hTabs);
    int target;
    BOOL ok;

    if (count < 2 || g_tabDragIndex < 0 || g_tabDragIndex >= count)
        return;
    if (!TabCtrl_GetItemRect(hTabs, g_tabDragIndex, &rcDrag))
        return;

    hti.pt = pt;
    target = TabCtrl_HitTest(hTabs, &hti);

    if (target < 0)
    {
        // Cursor outside the tabs: snap to the ends.
        RECT rcFirst, rcLast;

        if (TabCtrl_GetItemRect(hTabs, 0, &rcFirst) && pt.x < rcFirst.left)
            target = 0;
        else if (TabCtrl_GetItemRect(hTabs, count - 1, &rcLast) && pt.x > rcLast.right)
            target = count - 1;
        else
            return;

        ok = (target != g_tabDragIndex);
    }
    else
    {
        int dragWidth = rcDrag.right - rcDrag.left;

        if (target == g_tabDragIndex || !TabCtrl_GetItemRect(hTabs, target, &rcTarget))
            return;

        ok = (target > g_tabDragIndex) ? (pt.x >= rcTarget.right - dragWidth)
                                       : (pt.x <= rcTarget.left + dragWidth);
    }

    if (ok)
    {
        DocMove(g_tabDragIndex, target);
        g_tabDragIndex = target;
        g_tabHotClose = -1;
        InvalidateRect(hTabs, NULL, FALSE);
    }
}

static LRESULT CALLBACK TabsSubclassProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                         UINT_PTR uIdSubclass, DWORD_PTR dwRefData)
{
    (void)dwRefData;

    switch (msg)
    {
    case WM_PAINT:
    case WM_PRINTCLIENT:
    {
        LRESULT result = DefSubclassProc(hWnd, msg, wParam, lParam);
        HDC hdc = wParam != 0 ? (HDC)wParam : GetDC(hWnd);

        if (hdc != NULL)
        {
            TabDrawAllClose(hWnd, hdc);
            if (wParam == 0)
                ReleaseDC(hWnd, hdc);
        }
        return result;
    }

    case WM_LBUTTONDOWN:
    {
        POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };
        int closeIdx = TabHitClose(hWnd, pt);

        if (closeIdx >= 0)
        {
            g_tabPressClose = closeIdx;
            g_tabHotClose = closeIdx;
            SetCapture(hWnd);
            TabInvalidateClose(hWnd, closeIdx);
            return 0;
        }

        {
            TCHITTESTINFO hti = {};
            hti.pt = pt;
            g_tabDragIndex = TabCtrl_HitTest(hWnd, &hti);
            g_tabDragging = FALSE;
            g_tabDownPt = pt;
        }
        break;
    }

    case WM_MOUSEMOVE:
    {
        POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };

        if (g_tabDragIndex >= 0 && (wParam & MK_LBUTTON))
        {
            int dx = pt.x > g_tabDownPt.x ? pt.x - g_tabDownPt.x
                                          : g_tabDownPt.x - pt.x;

            if (!g_tabDragging && dx >= GetSystemMetrics(SM_CXDRAG))
            {
                g_tabDragging = TRUE;
                SetCapture(hWnd);
                SetCursor(LoadCursorW(NULL, IDC_SIZEWE));
            }

            if (g_tabDragging)
            {
                TabDragTo(hWnd, pt);
                return 0;
            }
        }

        {
            int hot = TabHitClose(hWnd, pt);
            TabSetHot(hWnd, hot);

            if (!g_tabTracking)
            {
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hWnd, 0 };
                if (TrackMouseEvent(&tme))
                    g_tabTracking = TRUE;
            }
        }
        break;
    }

    case WM_SETCURSOR:
        // "Move" cursor while the tab is being dragged.
        if (g_tabDragging)
        {
            SetCursor(LoadCursorW(NULL, IDC_SIZEWE));
            return TRUE;
        }
        break;

    case WM_MOUSELEAVE:
        g_tabTracking = FALSE;
        TabSetHot(hWnd, -1);
        break;

    case WM_LBUTTONUP:
    {
        POINT pt = { (short)LOWORD(lParam), (short)HIWORD(lParam) };

        if (g_tabPressClose >= 0)
        {
            int index = g_tabPressClose;
            BOOL hit = (TabHitClose(hWnd, pt) == index);

            ReleaseCapture();   // WM_CAPTURECHANGED clears the state
            if (hit)
                PostMessageW(GetParent(hWnd), WM_NOTBAD_CLOSETAB, (WPARAM)index, 0);
            return 0;
        }

        if (g_tabDragging)
            ReleaseCapture();

        g_tabDragIndex = -1;
        g_tabDragging = FALSE;
        break;
    }

    case WM_CAPTURECHANGED:
        g_tabPressClose = -1;
        g_tabDragIndex = -1;
        g_tabDragging = FALSE;
        InvalidateRect(hWnd, NULL, FALSE);
        break;

    case WM_NCDESTROY:
        RemoveWindowSubclass(hWnd, TabsSubclassProc, uIdSubclass);
        break;
    }

    return DefSubclassProc(hWnd, msg, wParam, lParam);
}

void NbTabsCreate(HWND hWnd)
{
    g_hWndTabs = CreateWindowExW(0, WC_TABCONTROLW, NULL,
                                 WS_CHILD | WS_VISIBLE | TCS_TOOLTIPS | TCS_HOTTRACK,
                                 0, 0, 0, 0,
                                 hWnd, (HMENU)(INT_PTR)ID_TABS,
                                 g_hInstance, NULL);

    if (g_hWndTabs == NULL)
        return;

    SendMessageW(g_hWndTabs, WM_SETFONT,
                 (WPARAM)(g_hFontMenu != NULL ? g_hFontMenu : g_hFontStatus), TRUE);
    NbTabsUpdatePadding();
    SetWindowSubclass(g_hWndTabs, TabsSubclassProc, 1, 0);
}

// ===========================================================================
// Notbad features: toggles, commands, extended status bar and version check.
// ===========================================================================

static void ToggleCurrentLineHighlight(void)
{
    g_settings.highlightCurrentLine = !g_settings.highlightCurrentLine;
    EditorApplyCurrentLineHighlight();
    UpdateEditMenuState(g_hWndMain);
    SettingsSave();
}

static void ToggleAutoIndent(void)
{
    g_settings.autoIndent = !g_settings.autoIndent;
    SettingsSave();

    // Invalidates the highlighted block, repaints the gutter and updates the status bar.
    EditorApplyIndentation();
    UpdateEditMenuState(g_hWndMain);
}

static void ToggleCodeHighlighting(void)
{
    size_t i;

    g_settings.codeHighlighting = !g_settings.codeHighlighting;

    EditorCancelUniversalHighlight();

    // Only the active document is processed now. The others (hidden editors)
    // are just marked as not synced and adjust on
    // DocActivate -> EditorSyncUniversalHighlight, when the tab receives focus.
    for (i = 0; i < g_documents.size(); ++i)
        NbDoc(g_documents[i])->bCodeHighlightSynced = FALSE;

    if (g_pActiveDoc != NULL)
    {
        EditorSyncUniversalHighlight(g_pActiveDoc);
        EditorUpdateCurrentLineHighlight(g_pActiveDoc->hEdit);
    }

    UpdateEditMenuState(g_hWndMain);
    SettingsSave();
}

static void ToggleWordWrap(void)
{
    g_settings.wordWrap = !g_settings.wordWrap;
    EditorApplyWordWrap(g_settings.wordWrap);
    InvalidateLineNumbers();
    if (g_pActiveDoc != NULL)
    {
        NbDoc(g_pActiveDoc)->bCodeHighlightViewValid = FALSE;
        EditorScheduleUniversalHighlight(g_pActiveDoc);
    }
    SettingsSave();
}

static BOOL NbHandleFeatureCommand(HWND hWnd, UINT id)
{
    switch (id)
    {
    case IDM_LINENUMBERS:
        NbLineNumbersToggle();
        return TRUE;

    case IDM_HIGHLIGHTLINE:
        ToggleCurrentLineHighlight();
        return TRUE;

    case IDM_HIGHLIGHTCODE:
        ToggleCodeHighlighting();
        return TRUE;

    case IDM_INDENT_TOGGLE:
        ToggleAutoIndent();
        return TRUE;

    case IDM_INDENT:
        ShowIndentDialog(hWnd);
        return TRUE;

    case IDM_WORDWRAP:
        ToggleWordWrap();
        return TRUE;

    case IDM_ZOOM_IN:
        EditorZoom(1);
        return TRUE;

    case IDM_ZOOM_OUT:
        EditorZoom(-1);
        return TRUE;

    case IDM_ZOOM_RESET:
        EditorZoomReset();
        return TRUE;

    case IDM_ENC_ANSI:
        EditorSetEncoding(ENC_ANSI);
        return TRUE;

    case IDM_ENC_UTF8:
        EditorSetEncoding(ENC_UTF8);
        return TRUE;

    case IDM_ENC_UTF8BOM:
        EditorSetEncoding(ENC_UTF8_BOM);
        return TRUE;

    case IDM_ENC_UTF16LE:
        EditorSetEncoding(ENC_UTF16LE);
        return TRUE;

    case IDM_SAVEALL:
        DocSaveAll();
        return TRUE;

    case IDM_FIND:
        FindTextDialog(FALSE);
        return TRUE;

    case IDM_FINDNEXT:
        FindNext();
        return TRUE;

    case IDM_FINDPREV:
        FindPrevious();
        return TRUE;

    case IDM_REPLACE:
        FindTextDialog(TRUE);
        return TRUE;
    }

    return FALSE;
}

// ===========================================================================
// Extended status bar: Ln/Col | auto-indent | encoding | percentage.
// The Ln/Col part takes the remaining space; the others have fixed width
// (in pixels at 96 DPI, scaled by the screen DPI) anchored to the right.
// ===========================================================================
#define STATUS_INDENT_WIDTH   90
#define STATUS_ENCODING_WIDTH 110
#define STATUS_PERCENT_WIDTH  70

static int s_statusPartsWidth = -1;

void NbStatusBarUpdateParts(int width)
{
    int parts[4];
    int dpi = 96;
    int minFirst;
    HDC hdc;
    int i;

    if (g_hWndStatus == NULL || width <= 0 || width == s_statusPartsWidth)
        return;

    hdc = GetDC(NULL);
    if (hdc != NULL)
    {
        dpi = GetDeviceCaps(hdc, LOGPIXELSX);
        ReleaseDC(NULL, hdc);
    }
    if (dpi <= 0)
        dpi = 96;

    parts[3] = -1;
    parts[2] = width - MulDiv(STATUS_PERCENT_WIDTH, dpi, 96);
    parts[1] = parts[2] - MulDiv(STATUS_ENCODING_WIDTH, dpi, 96);
    parts[0] = parts[1] - MulDiv(STATUS_INDENT_WIDTH, dpi, 96);

    // Narrow window: Ln/Col keeps at least one third and the others shrink.
    minFirst = width / 3;
    if (parts[0] < minFirst)
        parts[0] = minFirst;

    for (i = 1; i < 3; ++i)
    {
        if (parts[i] < parts[i - 1])
            parts[i] = parts[i - 1];
        if (parts[i] > width)
            parts[i] = width;
    }

    SendMessageW(g_hWndStatus, SB_SETPARTS, 4, (LPARAM)parts);
    s_statusPartsWidth = width;
}

void NbStatusBarCreate(HWND hWnd)
{
    int parts[4];

    g_hWndStatus = CreateWindowExW(0, STATUSCLASSNAMEW, NULL,
                                   WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
                                   0, 0, 0, 0,
                                   hWnd, (HMENU)(INT_PTR)ID_STATUS,
                                   g_hInstance, NULL);

    if (g_hWndStatus == NULL)
        return;

    // Real widths are set by NbStatusBarUpdateParts (LayoutChildren).
    parts[0] = 0;
    parts[1] = 0;
    parts[2] = 0;
    parts[3] = -1;
    SendMessageW(g_hWndStatus, SB_SETPARTS, 4, (LPARAM)parts);

    if (g_hFontStatus != NULL)
        SendMessageW(g_hWndStatus, WM_SETFONT, (WPARAM)g_hFontStatus, TRUE);

    ShowWindow(g_hWndStatus, g_settings.statusBar ? SW_SHOW : SW_HIDE);
}

void UpdateStatusBar(void)
{
    TextEncoding encoding = ENC_ANSI;

    if (g_hWndStatus == NULL || !g_settings.statusBar)
        return;

    if (g_hWndEdit == NULL)
        return;

    if (g_pActiveDoc != NULL)
        encoding = g_pActiveDoc->encoding;

    // EM_GETSEL returns only 16 bits per position and breaks above 64K.
    CHARRANGE cr = {};
    SendMessageW(g_hWndEdit, EM_EXGETSEL, 0, (LPARAM)&cr);
    int caret = (int)cr.cpMin;
    if (caret < 0)
        caret = 0;

    // Logical (paragraph) line/column, not visual: with word wrap
    // EM_LINEFROMCHAR would point to a continuation of the same line.
    int line = EditorGetParagraphNumber(g_hWndEdit, caret);
    if (line < 1)
        line = 1;
    int lineIndex = EditorGetParagraphStart(g_hWndEdit, caret);
    if (lineIndex < 0 || lineIndex > caret)
        lineIndex = 0;
    int col = caret - lineIndex;

    WCHAR szLine[128];
    WCHAR szCol[128];
    WCHAR szEnc[64];
    WCHAR szIndent[64];
    WCHAR szFormat[64];

    LoadStringResource(IDS_STATUS_LINE, szFormat, ARRAYSIZE(szFormat));
    StringCchPrintfW(szLine, ARRAYSIZE(szLine), szFormat, (UINT)line, (UINT)(col + 1));

    // Length in the same index space as RichEdit (CR, not CRLF).
    GETTEXTLENGTHEX gtl = {};
    gtl.flags = GTL_DEFAULT | GTL_NUMCHARS;
    gtl.codepage = 1200;
    int length = (int)SendMessageW(g_hWndEdit, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
    LoadStringResource(IDS_STATUS_COL, szFormat, ARRAYSIZE(szFormat));
    if (length <= 0)
        StringCchPrintfW(szCol, ARRAYSIZE(szCol), szFormat, 100u);
    else
        StringCchPrintfW(szCol, ARRAYSIZE(szCol), szFormat, (UINT)((caret * 100) / length));

    switch (encoding)
    {
    case ENC_UTF16LE: StringCchCopyW(szEnc, ARRAYSIZE(szEnc), L"UTF-16 LE"); break;
    case ENC_UTF16BE: StringCchCopyW(szEnc, ARRAYSIZE(szEnc), L"UTF-16 BE"); break;
    case ENC_UTF8_BOM: StringCchCopyW(szEnc, ARRAYSIZE(szEnc), EncodingName(ENC_UTF8_BOM)); break;
    case ENC_UTF8: StringCchCopyW(szEnc, ARRAYSIZE(szEnc), L"UTF-8"); break;
    case ENC_GB18030: StringCchCopyW(szEnc, ARRAYSIZE(szEnc), L"GB18030"); break;
    case ENC_OEM: StringCchCopyW(szEnc, ARRAYSIZE(szEnc), L"OEM"); break;
    default: StringCchCopyW(szEnc, ARRAYSIZE(szEnc), L"ANSI"); break;
    }

    RECT rc;
    GetClientRect(g_hWndMain, &rc);
    NbStatusBarUpdateParts(rc.right);

    SendMessageW(g_hWndStatus, SB_SETTEXTW, 0, (LPARAM)szLine);
    szIndent[0] = L'\0';
    if (g_settings.autoIndent)
        LoadStringResource(IDS_STATUS_AUTOINDENT, szIndent, ARRAYSIZE(szIndent));

    SendMessageW(g_hWndStatus, SB_SETTEXTW, 1, (LPARAM)szIndent);
    SendMessageW(g_hWndStatus, SB_SETTEXTW, 2, (LPARAM)szEnc);
    SendMessageW(g_hWndStatus, SB_SETTEXTW, 3, (LPARAM)szCol);
}

// ===========================================================================
// Version check (Notbad).
// ===========================================================================

// Reads the first line of version.html, removing BOM, spaces and line breaks.
static BOOL ParseRemoteVersion(const char* pData, DWORD cbData,
                               LPWSTR lpVersion, int cchVersion)
{
    DWORD i = 0;
    int n = 0;

    if (pData == NULL || lpVersion == NULL || cchVersion <= 0)
        return FALSE;

    if (cbData >= 3 && (BYTE)pData[0] == 0xEF &&
        (BYTE)pData[1] == 0xBB && (BYTE)pData[2] == 0xBF)
    {
        i = 3;
    }

    while (i < cbData &&
           (pData[i] == ' ' || pData[i] == '\t' ||
            pData[i] == '\r' || pData[i] == '\n'))
    {
        ++i;
    }

    while (i < cbData && n < cchVersion - 1)
    {
        char c = pData[i];

        if (c == '\r' || c == '\n' || c == '\0')
            break;
        if (c < 0x20 || c > 0x7E)
            break;

        lpVersion[n++] = (WCHAR)(BYTE)c;
        ++i;
    }

    while (n > 0 && (lpVersion[n - 1] == ' ' || lpVersion[n - 1] == '\t'))
        --n;

    lpVersion[n] = L'\0';
    return n > 0;
}

// Splits "major.minor.patch..." into integer components, ignoring any non-numeric
// separator ('.', '-', space etc.). Reading each component as an integer avoids the
// mistakes of treating the version as a single decimal number ("1.0.10" stays
// greater than "1.0.9").
#define VERSION_MAX_PARTS 8

static int ParseVersionParts(const WCHAR* lpVersion, int* parts, int maxParts)
{
    int count = 0;
    int i = 0;

    if (lpVersion == NULL || parts == NULL)
        return 0;

    while (lpVersion[i] != L'\0' && count < maxParts)
    {
        int value = 0;

        while (lpVersion[i] != L'\0' &&
               (lpVersion[i] < L'0' || lpVersion[i] > L'9'))
        {
            ++i;
        }
        if (lpVersion[i] == L'\0')
            break;

        while (lpVersion[i] >= L'0' && lpVersion[i] <= L'9')
        {
            if (value < 100000000)
                value = value * 10 + (lpVersion[i] - L'0');
            ++i;
        }

        parts[count++] = value;
    }

    return count;
}

// Compares two versions component by component. Equal components on the left are
// ignored (1 == 1); the first different one decides (0 == 0, 7 > 6). "1.0" and
// "1.0.0" are equivalent. Returns >0 if lpA is newer, <0 if lpB is newer and 0 if
// they are equal.
static int CompareVersions(const WCHAR* lpA, const WCHAR* lpB)
{
    int partsA[VERSION_MAX_PARTS] = {};
    int partsB[VERSION_MAX_PARTS] = {};
    int countA = ParseVersionParts(lpA, partsA, VERSION_MAX_PARTS);
    int countB = ParseVersionParts(lpB, partsB, VERSION_MAX_PARTS);
    int count = (countA > countB) ? countA : countB;
    int k;

    for (k = 0; k < count; ++k)
    {
        int valueA = (k < countA) ? partsA[k] : 0;
        int valueB = (k < countB) ? partsB[k] : 0;

        if (valueA != valueB)
            return (valueA > valueB) ? 1 : -1;
    }

    return 0;
}

static DWORD WINAPI VersionCheckThread(LPVOID lpParam)
{
    HWND hWnd = (HWND)lpParam;
    HINTERNET hSession;
    HINTERNET hRequest;
    char szData[256] = {};
    DWORD cbTotal = 0;
    DWORD cbRead = 0;
    DWORD dwTimeout = 5000;
    WCHAR szRemote[64];

    hSession = InternetOpenW(L"Notbad/" NOTBAD_VERSION,
                             INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0);
    if (hSession == NULL)
        return 0;

    InternetSetOptionW(hSession, INTERNET_OPTION_CONNECT_TIMEOUT,
                       &dwTimeout, sizeof(dwTimeout));
    InternetSetOptionW(hSession, INTERNET_OPTION_SEND_TIMEOUT,
                       &dwTimeout, sizeof(dwTimeout));
    InternetSetOptionW(hSession, INTERNET_OPTION_RECEIVE_TIMEOUT,
                       &dwTimeout, sizeof(dwTimeout));

    hRequest = InternetOpenUrlW(hSession, NOTBAD_VERSION_URL, NULL, 0,
                                INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE |
                                INTERNET_FLAG_NO_UI, 0);
    if (hRequest != NULL)
    {
        while (cbTotal < sizeof(szData) - 1)
        {
            if (!InternetReadFile(hRequest, szData + cbTotal,
                                  (DWORD)(sizeof(szData) - 1 - cbTotal), &cbRead) ||
                cbRead == 0)
            {
                break;
            }
            cbTotal += cbRead;
        }
        InternetCloseHandle(hRequest);
    }

    InternetCloseHandle(hSession);

    if (ParseRemoteVersion(szData, cbTotal, szRemote, ARRAYSIZE(szRemote)) &&
        CompareVersions(szRemote, NOTBAD_VERSION) > 0)
    {
        size_t cchCopy = (size_t)lstrlenW(szRemote) + 1;
        LPWSTR lpCopy = (LPWSTR)LocalAlloc(LMEM_FIXED, cchCopy * sizeof(WCHAR));

        if (lpCopy != NULL)
        {
            StringCchCopyW(lpCopy, cchCopy, szRemote);
            if (!PostMessageW(hWnd, WM_NOTBAD_NEWVERSION, 0, (LPARAM)lpCopy))
                LocalFree(lpCopy);
        }
    }

    return 0;
}

void StartVersionCheck(HWND hWnd)
{
    HANDLE hThread;

    if (hWnd == NULL)
        return;

    hThread = CreateThread(NULL, 0, VersionCheckThread, hWnd, 0, NULL);
    if (hThread != NULL)
        CloseHandle(hThread);
}


