# CHANGELOG IN STEPS

## v1.1.0 - 11/29/2026

### FIXES

#### Editing
* **RichEdit Beep Silenced:** The annoying system beep that triggers natively when moving the caret past the boundaries of the text has been completely silenced during editing.

#### Indentation
* **Background Highlight Sticking on Conversion:** Fixed a visual glitch where converting spaces to tabs while the cursor was on the first line with Highlight Current Line active would accidentally paint the entire document background with the highlight color.

#### File Tree
* **Drag-and-Drop Cancellation:** Pressing `ESC` while dragging folders or files now instantly terminates the drag operation, cleanly releasing mouse capture and restoring the cursor state.
* **Creation Abort Safety:** Pressing `ESC` during the creation or labeling of a new file or folder now completely aborts the process, closes any placeholder tabs generated, and wipes the pending item cleanly from disk.

#### Shortcuts & Menus
* **Gutter Shortcut Conflict:** Changed the Line Numbers shortcut from `Ctrl+Shift+N` to `Ctrl+Shift+G`. This resolves the interface conflict, ensuring `Ctrl+Shift+N` functions exclusively to create a New Folder when the File Tree is focused.

### IMPLEMENTATIONS

#### Context Menu
* **Editor Right-Click Menu:** Implemented a clean, dedicated context menu inside the RichEdit workspace providing quick access to native text operations: Undo, Cut, Copy, Paste, and Delete.

#### Selection & Highlights
* **Triple-Click Selection:** Added native triple-click support to seamlessly select an entire logical line or paragraph, fully compatible with Word Wrap.

#### Code Highlighting
* **Compound Assignment Operators:** The Universal Highlighter now intelligently recognizes multi-character compound assignment and concatenation operators. Operators such as `:=`, `+=`, `-=`, `*=`, `/=`, `%=`, `.=`, `..=`, and others will now accurately trigger the bold-italic highlight on the left-hand variable name instead of breaking on intermediate symbols.

---


## v1.0.91 - 11/11/2026

### HOTFIX

#### Editing
* **Stuck Highlight on Empty Lines:** With Highlight Current Line enabled, moving the cursor with the keyboard no longer leaves previously visited empty lines permanently highlighted after the cursor has moved away.
* **Stuck Highlight with Word Wrap:** The same stuck highlight no longer occurs with Word Wrap enabled when scrolling through a long document. The highlight now follows the text position, so empty lines are cleared correctly even after the view scrolls.

---


## v1.0.9 - 11/11/2026

### FIXES

#### Editing
* **Overwrite Cursor on an Empty Last Line:** With Highlight Current Line on, switching to Overwrite mode on a new, empty last line no longer leaves the old Insert cursor stuck on screen. Only the Overwrite cursor is shown.
* **Highlight on Empty Lines:** Highlight Current Line (`Ctrl+Shift+L`) now works when the cursor is on an empty line, and the whole line is shown highlighted.
* **Last Line Highlight:** Moving away from the last empty line with PgUp or Ctrl+Home no longer leaves it highlighted.

#### File Tree
* **Renaming Files:** Renaming a file no longer changes the name of the folder above it on screen.

### IMPLEMENTATIONS

#### Language
* **Integrated Translations:** The language JSON files were compiled in Notbad and are part of the application itself. The attached JSONs were: (en, de, es, fr, it, pt, tr). If the language you need is not in this list, you can create the translation JSON file inside the \lang folder from the Notbad executable; languages ​​in this folder have priority over compiled languages.

#### File Tree
* **New Folder:** With the File Tree in focus, press `Ctrl+Shift+N` to create a new folder in the current location.
* **Open with Enter:** Press Enter on a file in the File Tree to open it in a new tab.

---


## v1.0.8 - 11/09/2026

### FIXES

#### Editing:
* **Visual change to the keyboard cursor state:** In an empty file, with the cursor in Replace mode. Pressing ENTER would change the keyboard cursor state, but only visually.
* **Highlight Line:** Line highlighting never worked with the cursor at the beginning of an empty line.

#### File Tree
* **Update content:** When saving a file in the editor, it is now automatically listed in the Tree View.
* **Save location selection:** Now, when saving a file, the recommended save location will be the folder that is in focus in the Tree View.

### IMPLEMENTATIONS

#### File Tree
* **File operations via keyboard:** It is now possible to perform operations such as: Create (Ctrl+N), Rename (F2), Copy|Cut|Paste (Ctrl+C|X|V), and Delete (Del). You must be inside the File Tree to perform these operations.
* **Undo:** The last file operation can be undone with (Ctrl+Z).
* **Move with Mouse:** It is now possible to move folders or files in the File Tree.

---


## v1.0.7 - 11/08/2026

### FIXES

#### Editing
* **Replace All Undo Across Tabs:** Undoing a Replace All done with "All open files" now reverts the change in every affected tab with a single Undo.
* **Undo Selection:** After undoing a Replace, the restored text is no longer left selected.
* **Resize File Tree:** Resizing the file tree no longer paints the whole editor with the current line highlight color.
* **Replace Undo:** The Replace option in the Edit menu can now be undone, including when using the checkbox to replace in all files.

#### Interface
* **Empty File Scrollbar:** Opening Notbad with an empty file no longer shows the scroll bar at the bottom. It now appears only when the file has text and word wrap is off.

#### Version Check
* **Older Remote Version:** Notbad no longer warns about an update when the online version is older than the one you are using. You are only notified when a newer version is available.

#### Code Highlighting
* **Faster Typing:** Typing in code with highlighting is now faster. While you type, only the line you are editing is updated instead of the whole visible area.

### IMPLEMENTATIONS

#### Interface
* **Focus Navigation:** `Ctrl+1` moves you to the file tree when it is visible; `Ctrl+2` takes you back to the editor.

#### Menus
* **Find Previous:** Added Edit > Find Previous (`Shift+F3`) right below Find Next.
* **Zoom Menu:** Added View > Zoom as the first option, with Zoom In (`Ctrl++`), Zoom Out (`Ctrl+-`) and Reset Zoom (`Ctrl+0`). The zoom applies to every open tab.

---


## v1.0.6 - 11/06/2026

### FIXES

#### Help Menu
* **View Help:** The Help > View Help option now opens the Notabad manual from the project website in the default browser.
* **About Link Box:** Removed the focus rectangle around the GitHub link in the About dialog by taking the SysLink out of the tab order and moving the initial focus to OK.

#### Format Menu
* **Popup Width:** Increased the Format popup menu width by about 50% so long localized labels (e.g. "Quebra Automática de linha") fit comfortably.

### IMPLEMENTATIONS

#### Version Check
* **Update Check on Startup:** When starting, the background service checks if a new version of notbad is available. When the version obtained is different, Notbad shows a warning with both versions and offers the option to open the project page to download a new update. Network failures remain silent and never block startup.

---


## v1.0.5 - 11/06/2026

### FIXES

#### Code Highlighting
* **Paste Formatting:** Adjusted RichEdit to always paste text using a special pattern that ignores formatting, eliminating the risk of inheriting styles from other RichText editors.
* **Clipboard Formats:** Adjusted RichEdit so that text copies or cuts are always in Unicode format, preventing HighLighting Code formats from contaminating other editors.
* **Italic Cursor Bug:** Fixed a visual bug where disabling HighLighting Code while the mouse cursor was over an italicized word left the keyboard cursor in an italic state, even after the text reverted to normal.
* **Backspace Look-Behind:** Fixed an issue where deleting a HighLighting trigger character with BACKSPACE failed to trigger the look-behind, causing the word on the left to incorrectly keep its highlight.
* **Delete Cursor Bug:** Fixed a bug where pressing DELETE while the keyboard cursor was positioned between a left word and a right ":" or "=" would erase the trigger character and remove the highlight, but leave the keyboard cursor format in italic.
* **Block Indentation Refocus:** Fixed an issue where shifting block indentation forward with TAB or backward with Shift+TAB caused the block with HighLighting to lose its formatting.

#### Editing
* **Enter at Line Start:** Adjusted the behavior so that if the keyboard cursor is at the absolute beginning of a line, pressing ENTER will prevent it from seeking indentation and instead keep it at the start of the next line.

### IMPLEMENTATIONS

#### Code Highlighting
* **Viewport Chunk Engine:** Implemented a new chunk-based engine in the viewport, optimized to update HighLighting exclusively within the visible editing area.

#### Shortcuts
* **Word Wrap:** Added a shortcut key for the Format -> Word Wrap menu (`Ctrl+W`).

---


## v1.0.4 - 11/05/2026

### FIXES

#### Font
* **Change Font:** When editing a code with active HighLighting, changing the font causes all text to lose its highlight.
* **Window Sync:** When changing the font in one window, the other open windows fail to maintain the same zoom and size that should be standard for all windows.

#### Tabs
* **File Duplication:** Dragging an already open file into Notbad would open another tab with a replicated file. Now, when attempting this procedure, the tab containing the file simply receives focus; however, if the file is dirty, the user is asked whether it should be replaced (discarding changes) or not opened.

#### Line Numbers
* **Block Highlighting:** A bug occurs when placing the cursor on an empty line below the block above, causing that line to incorrectly become part of the block.

#### Code Highlighting
* **Formatting Inheritance:** When disabling HighLighting Code while inside a word that was highlighted, continuing to type would cause the new text to inherit the formatting of the old highlight.
* **Shortcut Inconsistency:** With more than one tab open and focus on the File Tree, turning off HighLighting via the shortcut makes the editing across tabs inconsistent.

### IMPLEMENTATIONS

#### File Tree
* **Folder Drag and Drop:** Dragging a folder into Notbad will make it open the File Tree exactly at the dragged folder.

#### Indentation
* **Shortcut Key:** Added a shortcut to turn indentation on and off. The shortcut reference is visible in the Format -> Indent menu on the right side of the Auto-indent combo, using the shortcut "Ctrl+Shift+I".

#### Code Highlighting
* **Universal Formatting:** New formatting rules for the Universal HighLighting Code. Words to the left of " = " are now rendered in bold italic, and words to the left of " : " are rendered in italic.

#### Compatibility
* **Backward Compatibility:** Compiled in Visual Studio 2017 to guarantee compatible components starting from Windows 7, adopting only the x64 version.

#### Localization
* **Language Support:** Automatically set based on the default Windows language; Notbad will then look for a json in `/lang` folder relative to the executable. For example, if the language is `es-AR` and `AR` is not in the list, it will fall back to the default `es`. If the language file does not exist in that folder, Notbad will check the JSON files embedded within the build for the specific language file. If it is still not found, it will default to `en` (English), which is also included within the build.

---


## v1.0.3 - 11/04/2026

### FIXES

#### Editing
* **Insert:** Revised the keyboard cursor system for "insert" mode: when zooming or scrolling, the cursor reverts to its default appearance while remaining in "insert" mode.
* **Replace area:** When selecting an area and typing to replace the content, the text is replaced; however, subsequent characters typed would incorrectly appear as "selected."
* **Selecting area with Mouse:** When selecting text with the mouse by clicking in a paragraph and dragging downward, each new line the mouse reaches becomes the highlighted line. Previously, when performing the same action by dragging upward, the highlighted line would remain stuck on the line where the selection began.

#### Indentation
* **Replace area with ENTER:** The keyboard cursor no longer positions itself within the indentation area when "indent" mode is enabled and the ENTER key is pressed within a selected block.

#### Line Numbers
* **Zooming:** When zooming in the editor with "Word Wrap" enabled, the line height would become excessive. Previously, the line number was aligned to the top; it is now centered.

### IMPLEMENTATIONS

#### View Menu
* **Highlighting Code:** An option to visually highlight elements of source code. It uses a minimalist, universal approach applicable to all code (`Ctrl+Shift+K`).
* **Line Numers with HighLight:** This is in addition to highlighting the currently indented blocks.

---


## v1.0.2 - 11/03/2026

### FIXES

#### Editing
* **Delete:** Explicit handling of the key, deleting the selection or the character to the right (including surrogate pairs). With auto-indentation enabled and the style set to "Spaces", at the absolute beginning of the line, Delete consumes up to the next indentation level (tabWidth spaces), limited to the existing spaces. With auto-indentation disabled or the style set to "Tabs", it deletes one character at a time. Intermediate repainting was suppressed to prevent flickering by marking the text snippet before deleting; indentation Backspace received the same treatment.
* **Click Focus:** When reactivating an inactive window, the first click on the text positions the cursor at the clicked point. Clicking with Shift preserves the selection.
* **Clipboard Shortcuts:** Shift+Delete cuts the selection, Shift+Insert pastes, and Ctrl+Insert copies. Previously, the Delete key handling intercepted Shift+Delete and deleted without copying, causing Shift+Insert to paste outdated content. Ctrl+Delete and Alt+Delete continue to be handled by RichEdit (delete word, etc.).
* **Unsaved State:** In a clean file, pressing the Shift+Ctrl keys and releasing them left the file in a dirty/unsaved state.

#### Interface
* **Status Bar:** Adjusted the size of the status bar components according to the window resizing.
* **Auto-Indent Notification:** When activating auto-indent mode, the status bar displays that the mode is active.
* **Tree File State:** Saves the state of the Tree File when closing the program.

#### Indentation
* **Configuration Loading:** Indentation settings (enabled/disabled, width, and style) are loaded and applied when opening the editor for the current editing session.
* **Indent Using Group:** Added the "Indent using" group to the indentation configuration, with "Spaces" (default) and "Tabs" buttons.
* **Enter Key:** Enter with auto-indentation copies the indentation of the previous line, already normalized to the configured style (spaces or tabs).
* **Tab Key (No Selection):** Tab without selection inserts the configured indentation: advances to the next tab stop with spaces or inserts a tab when the style is "Tabs".
* **Block Indentation:** Tab/Shift+Tab in blocks use the configured indentation unit.
* **Conversion Options:** The conversion options for Tabs -> Spaces and Spaces -> Tabs were maintained.

#### Line Numbers
* **Vertical Scroll Tracking:** Numbering now continuously follows the vertical scroll position of the text area using a short timer while numbers are visible. This covers smooth mouse wheel scrolling, auto-scroll when typing/pasting, Enter at the end of the visible area, and Page Down, which previously left the numbering outdated because invalidation occurred before the actual displacement. The timer only repaints when the position actually changes and is terminated when numbering is hidden.

### IMPLEMENTATIONS

#### View Menu
* **Highlight Current Line:** Added the "Highlight Current Line" option to the View menu. With this option active, the current line in the editor is highlighted with a light gray tone.

#### Format Menu
* **Encoding:** Added the "Encoding" option to the Format menu, allowing the definition of the text codec in the current edit for formats such as: ANSI (Win-1252), UTF-8, UTF-8 BOM, UTF-16 LE (Unicode). When choosing the format for already edited text, it is possible to choose between: reading the text as it appears and just saving in the new format, or reloading the file with the new format. New documents or empty files now automatically use the UTF-8 standard.

---


## v1.0.1 - 11/01/2026

### IMPLEMENTATIONS
* **Multi-Document Support:** Migration to multiple documents with tabs and RichEdit.
* **Tab Management & CLI:** Save All, Close Tab, drag-and-drop into a new tab, and CLI replacing the initial one.
* **Find/Replace:** Built-in Find/Replace with global scope and case sensitivity.
* **TreeView:** On-demand TreeView.
* **Line Numbering:** Implementation of line numbers.
* **Indentation Tools:** Auto-indent, block indentation, and Tabs <-> Spaces converter.
* **Undo History:** Multi-level Undo per tab.
* **Documentation:** Update of About section, version, and documentation.

---


## v1.0 — Initial Base

### IMPLEMENTATIONS
* **Project Start:** Ground-up reimplementation of a classic Notepad-like editor.
* **Initial Version:** Initial version in C++ (toolset v141 / VS 2017) produced with opencode.
* **Core Features:** Single document, classic Edit, menu and shortcuts, encoding, native find/replace, printing, font, and registry configurations.
