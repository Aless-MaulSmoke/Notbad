#pragma once

#include "notbad.h"
#include <commctrl.h>

// ===========================================================================
// window_nb - Notbad layer for the main window side.
//
// Holds the line-number gutter (separate NotbadLineNumbers window) and the
// File Tree. window.cpp (base/Notepad) only calls the public API below.
// ===========================================================================

void NbLineNumbersCreate(HWND hWndParent);
void NbLineNumbersToggle(void);
void NbLineNumbersOnEdit(HWND hEdit);
int  NbLineNumbersWidth(void);
void NbLineNumbersCleanup(void);

// --- Notbad message routing / timers on the main window ---
void NbInit(HWND hWnd);
void NbShutdown(HWND hWnd);
void NbOnSize(void);

// Returns TRUE if the message was handled; in that case *pResult holds the result.
BOOL NbHandleMessage(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* pResult);

// --- Tab bar ---
int  NbTabsHeight(void);
void NbTabsCreate(HWND hWndParent);
void NbTabsUpdatePadding(void);
void NbTabsClearHot(void);
void NbTabsApplyFont(void);

// --- Extended status bar ---
void NbStatusBarCreate(HWND hWndParent);
void NbStatusBarUpdateParts(int width);

// --- File Tree: core ---
BOOL      IsTreeVisible(void);
int       ClampTreeWidth(int width, int clientWidth);
BOOL      GetTreeSplitterRect(RECT* prc);
void      TreeRestoreFocus(void);
WCHAR*    GetTreeItemPath(HTREEITEM hItem);
void      ClearFileTree(void);
void      JoinTreePath(LPWSTR lpBuffer, size_t cchBuffer,
                       LPCWSTR lpDirectory, LPCWSTR lpName);
void      PopulateTreeItem(HTREEITEM hParent, LPCWSTR lpPath);
BOOL      GetTreeTargetDirectory(HTREEITEM hItem, LPWSTR lpDir, int cchDir);
HTREEITEM FindTreeItemByPath(HTREEITEM hItem, LPCWSTR lpPath);
void      RefreshFileTree(void);
void      OpenFolderInTree(LPCWSTR lpPath);
void      OpenFolderDialog(HWND hWnd);
void      OpenPathFromTree(LPCWSTR lpPath);
void      SaveFileTreeState(void);
void      RestoreSavedFileTree(void);
void      ToggleFileTree(void);

// --- File Tree: operations/undo/clipboard/label edit ---
UINT  GetTreeRenameDoneMessage(void);
BOOL  TreePathMatchesOrContains(LPCWSTR lpBase, LPCWSTR lpPath);
void  TreeClearClipboardMark(void);
void  TreeCopyOrMoveItem(LPCWSTR lpSrc, LPCWSTR lpDestDir, BOOL bMove);
void  HandleTreeClipboardKey(HTREEITEM hItem, WCHAR wVKey);
BOOL  TreeUndoLastOperation(void);
void  TreeSelectItemByPath(LPCWSTR lpPath);
BOOL  HandleTreeBeginLabelEdit(NMTVDISPINFOW* ptvdi);
BOOL  HandleTreeEndLabelEdit(NMTVDISPINFOW* ptvdi);
void  TreeBeginRename(HTREEITEM hItem);
BOOL  TreeDeleteSelected(void);
void  TreeCreateNewFile(void);
void  TreeCreateNewFolder(void);

extern std::wstring g_treeClipboardPath;
extern BOOL         g_treeCutPending;
