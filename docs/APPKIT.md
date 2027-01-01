# AppKit 1

Use `<gui/appkit.h>` in a C11 program with the SDK's GUI rule. See
[Build an application](APP_SDK.md) for packaging and
[the gallery](../examples/app-sdk/gallery.c) for a working window.

## Compatibility and lifetime

`AK_VERSION` is 1. The [symbol inventory](../sdk/appkit.symbols) lists the
public C functions in `libokgui.a`. Within this version the names, signatures,
existing numeric constants, four signed pixel coordinates in `ak_rect`,
calling conventions, ownership, callback order and documented results
remain compatible. Additions can introduce new symbols, kinds and flags.
Breaking changes require a new application interface and header version.
Pin one manifest for the whole build. Each static executable keeps its own
implementation. The layout of the opaque `ak_app` and `ak_view`, glyphs,
font coverage, palette values and implementation limits can change.
The lower-level okgui structs and image decoder are specific to a build.
Never serialise them or allocate an opaque handle yourself.

- Use one UI thread. Create, configure, run and destroy the application on
  that thread. All callbacks except the worker run there. Callback data
  remains yours. Keep it alive until the registration ends or destruction
  returns. Do not reenter the event loop or destroy the app in a callback.
- Handles must be live and belong to the same app. The app owns all views,
  fonts and copied UTF-8 strings. A view remains valid until destruction.
  Inputs are borrowed for the call unless specified. No caller releases a
  view. Read and load results belong to you and require `free`.
- A status is zero on success or a positive errno value on failure. Check it
  before using output parameters. Common results are `EINVAL` for a bad kind,
  range or geometry, `ENOMEM` for allocation, `ENOSPC` for full registries
  and `EBUSY` during an incompatible operation such as a reserved input
  method commit. Queries return the stated value directly.

## Window and layout

| Function | Contract |
| --- | --- |
| `ak_create` | Write a new app to `out`. Supply a stable program ID and a font directory or NULL for the desktop's UI and fallback subsets. IDs and settings keys use 1–31 ASCII letters, digits, dots, underscores or hyphens and cannot start with a dot. |
| `ak_destroy` | Join outstanding work, release all views and free the app. NULL is safe. |
| `ak_style` | Replace the style with a bitwise combination of `AK_DARK`, `AK_REDUCED_MOTION` and `AK_RTL`, plus an em size from 12 to 32 pixels. Initial values are light and 14. Menus and list metrics are measured again. Choose room for large text when laying out controls. Reduced motion keeps pressed buttons stationary. The native desktop can also enable it for all windows. |
| `ak_run` | Open a window with title and content dimensions of 16–4096 pixels, dispatch until close or quit, join any remaining worker, close and return status. Use the graphical session's inherited desktop. |
| `ak_quit` | Ask the running loop to end. Safe outside the loop. |
| `ak_cell` | Write the zero-based, row-major cell of a rectangle to `out`. Specify positive columns and rows, a nonnegative pixel gap and flags. Integer partitioning distributes spare pixels. `AK_RTL` mirrors the column positions. Every cell needs at least one pixel. |
| `ak_add` | Append a view of the given kind, bounds, optional text, optional action and user data. Return it through `out`. Up to 36 views including menus. Bounds start at nonnegative content coordinates, are at least 12 by 12 and end at or before 32767. Text is limited to 4096 bytes. Collections start empty. |
| `ak_place` | Change a view's bounds. This also places its attached menu or panes. Menus follow their anchor. |
| `ak_bounds` | Return the current rectangle in window coordinates. |
| `ak_show` | Show or hide a view. A dialog opens modally and restores previous focus on dismissal when still eligible. A second dialog returns `EBUSY`. Toasts and dialogs start hidden. Menus open from their button. |
| `ak_enable` | Enable or disable a focusable view. Disabling or hiding a view clears its focus and cancels its own press or drag. A press, selection drag or row drag on another view continues. |
| `ak_focus` | Focus a visible enabled interactive view. The first eligible view starts focused. Tab and Shift+Tab wrap through creation order, skipping hidden, disabled and passive views. |
| `ak_focused` | Return the focused view, active modal dialog or NULL. |
| `ak_escape` | Assign a button to Escape. A fresh press invokes it while it is visible and enabled. Open menus, dialogs, toasts and drag cancellation take precedence. |
| `ak_primary` | Set or clear a button's primary accent and bold caption. |

## Content and actions

An `ak_action` takes the originating view, an integer and the registered
user pointer. Actions run synchronously on user input. Programmatic setters
redraw without activating the control. All rows and choices start at zero.

| Function | Contract |
| --- | --- |
| `ak_set_text` | Copy a caption or replace the single-line field contents. Replacement clears the selection and puts the caret at the end, even when passed the field's own `ak_text` result. At most 4096 UTF-8 bytes. |
| `ak_text` | Borrow the NUL-terminated caption or field contents until the next edit, replacement or destruction. |
| `ak_append` | Copy one list, tab, menu, table or tree row. Maximum 4096 rows and 4096 bytes per row. Depth must be zero except in a tree. Table cells are separated by tabs. The first row sets the column count, from 1 to 32. |
| `ak_clear` | Remove all rows, reset scrolling and selection and close the menu if open. |
| `ak_set_value` | Select an existing row or tab, reveal a tree path, scroll to a clamped pixel offset, or set progress or split position in the range 0–100. Out-of-range selections return `ERANGE`. |
| `ak_value` | Return the selected row or tab (−1 if empty), scroll offset, percentage, dialog choice or toast visibility. A tree returns the original insertion number even with hidden branches. |
| `ak_menu` | Attach a single menu to a button, taking over its action. Return the menu via `out`. Its callback receives the chosen row. Native windows can present it as a grabbed popup. |
| `ak_panes` | Bind two distinct ordinary views to a split at least 32 pixels wide. The divider takes 8 pixels. Each pane keeps 12 pixels plus its share of the rest. Use one split per pair. Nested splits, overlays and menus cannot be panes. |
| `ak_content` | Set a scroll area's content height (0–10,000,000), painter and user data. The painter gets the view, borrowed clipped `gui_canvas*`, scrolled content origin and user data. Include `<gui/gui.h>` for drawing. Draw only within the clip and leave the model unchanged during paint. |
| `ak_accept` | Register or clear a drop handler. Drag a row more than four pixels and release on this view. The handler gets target, source, original row and user data. A cancelled grab drops nothing. No data leaves the window. |
| `ak_copy` | Offer a copied UTF-8 string through the active window clipboard. Requires a focused window with input, at most 1 MiB. |
| `ak_paste` | Focus a field and request text. Success means requested. Only the latest valid reply is inserted. Lost focus, stale replies and transfer errors leave the field unchanged. |

| Kind | Mouse and keyboard |
| --- | --- |
| `AK_LABEL`, `AK_PROGRESS` | Passive. A progress bar draws a fraction. Neither takes focus or an activation. Both can receive drops. |
| `AK_BUTTON` | Click and release inside, Enter or Space activates with 0. With a menu, click an item or use arrows and Enter. Escape dismisses. |
| `AK_FIELD` | Click to position, drag to select, double-click for a word, triple-click for the line. Use arrows, Shift, Home, End, Backspace, Delete and Ctrl+A/C/X/V. Enter activates with 0. Native input method composition, reservation and commit use the focused field. Newlines in pasted text become spaces. |
| `AK_LIST`, `AK_TABLE` | Click to select. Use Up, Down, Home, End, Page Up or Page Down. Wheel scrolls. Enter and double-click activate the selected row. Each table cell clips independently. |
| `AK_TREE` | List navigation plus Left to collapse or move to the parent, Right to expand or enter the first child. Click the disclosure mark to toggle. Clicking its leading indentation selects the row without toggling. Supply preorder depths 0–31, starting at 0 and increasing by at most one per row. |
| `AK_TABS` | Click or press Left or Right to select and activate. Show the relevant page in the callback. |
| `AK_SCROLL` | Click to focus. Scroll by wheel, Up, Down, Page Up or Page Down. |
| `AK_SPLIT` | Drag the divider or use Left, Right, Home and End. Horizontal movement is relative to the point grabbed. A change reports the new percentage. |
| `AK_DIALOG` | Minimum 160 by 80. Click Cancel or OK, switch with Tab or arrows, confirm with Enter or Space. Escape or a window close answers Cancel. Reports 0 or 1 after dismissal. |
| `AK_TOAST` | Click or press Escape to dismiss with 0. Use a one-shot timer for automatic dismissal. |

Click targets follow the painted rows and tab divisions. A border or the
space below the last drawn row cannot select, activate or start dragging
a list, table, tree or menu item.

While the input method has reserved a commit, changing focus, opening a
dialog, hiding or disabling the reserved field and replacing field text
return `EBUSY`. Other views can still change visibility or enabled state.
A timer can dismiss a toast while the field waits for its commit.

Directional text stays in logical UTF-8 order. AppKit shapes text with
HarfBuzz. Fields and the editor share [Unicode grapheme boundaries](DESKTOP_APPS.md#rebuilding-and-checking-grapheme-data).
Field arrows move to the next distinct visual caret position.
Shift extends the selection and an unmodified arrow collapses it to the
endpoint on that side. `AK_RTL` places directional runs from right to left,
right-aligns text including dialog and toast messages, and mirrors tab,
tree and pane navigation. A font change within a run preserves its
direction. For example, `版本3发布` reads left to right under either style.
Neutrals inherit the current direction and decimal digits stay together,
including full-width digits. This is a limited single-line model without full
Unicode bidirectional embedding or isolate resolution. Many Arabic and Hebrew
letters have no glyph in the stock fonts. Each unsupported base displays
its hexadecimal code in a box. Supply covering faces
under the same filenames in a custom font directory for those scripts.

## Services

| Function | Contract |
| --- | --- |
| `ak_read` | Read a regular file with a byte limit and refuse a final symlink. Return a newly allocated buffer with an extra NUL and its binary length. Oversize returns `EFBIG`. |
| `ak_write` | Write exactly the given bytes using the desktop's durable replacement and parent sync. A sync error can follow publication. Use the lower-level document API when editing against an expected file identity. |
| `ak_load` | Load a newly allocated string from `$HOME/.config/APP_ID/KEY`. Missing values return `ENOENT`. |
| `ak_save` | Store up to 4096 bytes as a private 0600 file with durable replacement. Requires an absolute HOME and user-owned configuration directories. Final links are refused. This namespace separates settings by convention within the same account. |
| `ak_set_notifier` | Register a synchronous optional notification provider and borrowed context, or pass NULL to remove it. |
| `ak_notify` | Call that provider with its context, app ID and borrowed message. Return its status or `ENOTSUP` if absent. No desktop notification service is assumed. Use an in-window toast for local feedback. |
| `ak_timer` | Set or replace an integer ID, positive millisecond delay, repeat flag, tick callback and user data. Up to 16 IDs. The monotonic deadline starts at registration. Ticks receive app, ID and user. Late intervals coalesce. A one-shot expires before its callback, which can register another timer. |
| `ak_cancel_timer` | Remove the ID, or return `ENOENT` if absent. Cancellation inside a tick is supported. |
| `ak_background` | Start one pthread per accepted job, with at most one outstanding per app. Returns `EBUSY` if occupied. The worker receives user data and returns an integer. Never touch views, fonts or window state there. A watched pipe wakes the loop, which joins, frees the slot and calls completion with app, result and user. Submitting before run is allowed. Shutdown joins without calling a pending completion. Bound blocking work accordingly. |

## C++ convenience header

`<gui/appkit.hpp>` provides the noncopyable `ok::application` owner. Default
construction is empty. `create(id, fonts)` calls `ak_create` once and returns
`EALREADY` if already open. `get()` borrows the C handle. `add(kind, rect,
text, view, action, user)` passes the output view by reference and defaults
the callback and user to null. `run(title, width, height)` forwards to
`ak_run`. Destruction calls `ak_destroy`. Callbacks must never throw across
the C boundary. The wrapper needs no separate binary. Use a C++-enabled SDK
for C++ applications. All bundled examples build as C.
