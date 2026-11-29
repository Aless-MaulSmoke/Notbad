#pragma once

#include "notbad.h"

// ===========================================================================
// editor_nb - Notbad editor layer (RichEdit + subclass).
//
// Owns the RichEdit creation (class, style, limits, events, font and initial
// colors) and the RichEditSubclassProc. document.cpp (base) only requests the
// ready window through NbCreateRichEdit and manages the document lifecycle.
// ===========================================================================

HWND NbCreateRichEdit(Document* pDoc);

// RichEdit context menu (right mouse button / keyboard). Called by the subclass
// and, as a fallback, by the main window when WM_CONTEXTMENU is delivered there.
void NbShowRichEditContextMenu(HWND hEdit, LPARAM lParam);

// ===========================================================================
// Per-document state for Notbad features. struct Document (base) does not
// carry highlight/indentation/overwrite/blank-line band. This module owns the
// structure; the base only stores a Document* as a key.
// ===========================================================================
struct NbDocState
{
    ITextRange* pHighlightRange;
    ITextRange* pSelectionRange; // selected span using NOTBAD_ACTIVE_TEXT_COLOR
    int          fgPrevSelLen;    // selection length at the last color update
    int          fgPrevTextLen;   // text length at the last update (-1 = unknown)
    BOOL         bOverwrite;      // Overwrite mode (Insert key), per document
    RECT         rcBlankHighlight;       // blank-line band painted manually
    int          blankHighlightPos;      // text position of the rcBlankHighlight band
    BOOL         bBlankHighlightPainted; // rcBlankHighlight is still on screen
    BOOL         bReplaceAllPending;     // last action was a Replace All across all tabs
    // Code highlighting has two independent states:
    //  - editing: only the current (and previous) paragraph is redone immediately;
    //  - viewport: the visible block is redone by the timer when the screen changes.
    int          codeHighlightViewStart;
    int          codeHighlightViewEnd;
    int          codeHighlightViewFirstLine;
    BOOL         bCodeHighlightViewValid;
    BOOL         bCodeHighlightNeedsClean;
    int          codeHighlightParaStart;
    int          codeHighlightParaEnd;
    BOOL         bCodeHighlightParaValid;
    BOOL         bCodeHighlightParaDirty;
    BOOL         bCodeHighlightSynced;
    int          indentBlockFirst;
    int          indentBlockLast;
    int          indentBlockBase;
    int          indentBlockParaCount;
    int          indentBlockKind;
    int          indentBlockAnchorPara;
    BOOL         bIndentBlockValid;
};

// Notbad state for a document (created on demand, zeroed). Never NULL for a
// valid pDoc. Destroyed with NbDocStateDestroy.
NbDocState* NbDoc(Document* pDoc);
void        NbDocStateDestroy(Document* pDoc);
