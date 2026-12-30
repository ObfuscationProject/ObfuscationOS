# Keyboard use

Source walk of the shipping desktop on astra/5-keyboard, before repairs.
The two directions of Tab follow creation order, skipping hidden and disabled
widgets. Ordinary buttons take Enter or Space. Lists take Up, Down, Home,
End and Page keys. Their selection colour and border show focus. The shared
list handler has no name lookup, scroll views lack Home and End, and button
groups have no arrow navigation. The repeat filter allows movement and text,
including Space and Delete. Application shortcuts still need press checks.

| Program or surface | Walk and findings |
| --- | --- |
| Files | Starts on contents. Tab goes to Name and actions, reverse to places and path. Enter opens or restores. The grid has arrows, range and page movement. Cut, copy, paste and F5/F6 cover drops. Conflict letters work but focus stays behind the question and Tab and Enter do nothing. Empty folders, Trash and previews need guidance. Check selection on refresh and Escape after Delete. |
| Editor | Starts on text. File, path, Open and text cycle. F10 and Ctrl+Tab work. Find has its own Enter, Tab and Escape. Recent closes on any arrow, has no focused row or empty explanation. Open, paste and save surface errno. Preserve the presented-warning checks for discard and replacement. |
| Terminal | Grid keys belong to the PTY. Tab switching, Find, copy and close have chords. Close and clipboard questions require a fresh chord after drawing. Zoom, arbitrary selection and link inspection rely on pointer gestures. |
| Settings | Names first, then language and wallpaper. Subpages have Back or Escape. Display trial starts on Back. Check disabled lists, network tabs, sound, save errors and repeat during key capture. |
| Task Manager | Process list first. Search already jumps to results. Ctrl+1 through Ctrl+6 cover the headers. The end question starts on Cancel but Tab can leave the answers. A vanished PID clears the cursor. A vanished service resets to the first row. Empty results and signal errors lack useful next steps. |
| Logs | Sources first, then text and toolbar. Enter reloads, Escape closes Find to sources. Empty and filtered tails look blank. Messages expose system paths and error numbers. |
| Disks | AppKit inventory and actions. Cancel first on erase, then Erase, Cancel returns to list. Escape does not run Cancel. Empty guidance already present. Notices and vanished media belong to the other lane. |
| Packages | Search, tabs, list, details and actions. Enter and Down reach rows. Review starts on Continue, cancellation loses the invoking control, empty tabs and searches share one vague message. |
| Viewer | Toolbar has no initial focus. Page keys navigate, arrows pan instead of drag. Escape closes. Held R rotates repeatedly. An empty directory needs a next step. |
| Calculator | Entry first, then mode, tools, history and 25 keys. Up and Down recall. Keypad has no directional movement. The close warning reuses Copy and Paste without focusing Keep or isolating answers. Empty history has no hint. |
| Screenshot | Mode, delay, Cancel and Capture. Arrows move the rectangle, Shift resizes, Ctrl accelerates. Escape asks and Keep starts focused. Save failure shows a number. |
| Help | Uses Editor and its menu, document, scrolling, Find and close paths. No independent input loop. |
| About | Done first, reverse Tab to release lines. Enter closes via Done. Missing release data has a terse fallback and an empty file leaves no row. |
| Greeter | Name or password first. Account list leads to password on Enter. Power confirmation starts on Cancel. Verify repeat isolation on form changes and arrow access to answers. |
| Lock | Password, submit and language, no power controls. Escape clears secrets, failure returns to password. Keep account lookup separate from secret input. |
| Launcher | Arrows, Tab in both directions, boundaries and pages work. Shift+F10 opens native pin actions. No prefix selection. Empty menu gives no remedy. |
| Panel | Native Super+P reaches task actions, pins, clock, audio and faults. Power starts on Lock and confirmation on Cancel. Notifications lack boundary and page keys. Launch errors expose numbers. |
| Switcher | Alt+Tab and reverse cycle local tasks. Modifier release accepts, Escape cancels. The local preview has no rows for plain arrows. Check remote routing separately. |
| Installer | Review starts in the confirmation field. Tab skips Install until the name matches, but a modifier can steal focus back. Arrows select targets. No boundary or page keys. Unavailable rows can leave focus on an absent Review button. |

## Changes and keyboard routes

* Questions about replacing files, ending a task, leaving Calculator or
  discarding a screenshot start on Cancel or Keep. Tab and Shift+Tab
  cycle within the answers. Arrows move in either direction. If focus has
  strayed outside the group, the next key restores the safe answer. A held
  activation key cannot confirm. Package review starts on Cancel, keeps
  the details reachable, and restores the invoking action on cancellation.
* In Files, use R, K, S and A for Replace, Keep both, Skip and Apply to all.
  The Trash button returns focus to contents for the second Delete.
  Enter withdraws a permanent deletion or emptying question. Escape
  cancels. A refresh follows the named row or keeps the nearest position.
  Use Ctrl+X or Ctrl+C and Ctrl+V for a move or copy between directories.
* On a list or menu, type a name to select it. A new prefix starts after
  the current selection and wraps once. A further letter extends the
  match or starts a new prefix on a miss. Moving by key or changing focus
  clears the prefix. Matching folds ASCII case. It uses key text, without
  a timer or an input method session. A held letter cannot activate a row.
  Files uses the filename, Task Manager the process name, Sound the
  program name, and an AppKit tree searches visible rows only.
* Arrow keys move between enabled buttons on the same row or column.
  Open widget menus take Tab in both directions and Space or Enter.
  Scroll views take Home and End. AppKit splitters already take Left,
  Right, Home and End. AppKit gained an optional Escape button. About
  uses Done and Disks uses Cancel. Menu, dialog, toast and drag handling
  take precedence. Disks media handling and notices are unchanged.
* Editor and Help use Ctrl+E for Recent. Arrows, Tab in both directions,
  Home, End, Page Up, Page Down and filename prefixes select a row.
  Enter opens, Escape returns, and digits 1 to 6 still open directly.
  The overlay suspends text input to the underlying document.
* Terminal reserves Ctrl+Shift+M for selection. Arrows, Home, End and
  page keys move by cells, lines or screens. Shift extends. Ctrl+Shift+C
  copies. Enter copies or previews the link at the moving end. Copying
  a link still needs Ctrl+Shift+Y after presentation. Escape cancels.
  Ctrl+= and Ctrl+- zoom. Enter on a close warning stays out of the PTY.
* Settings restores the network status cursor, clamps a shrinking display
  list and returns to Back when controls disappear. A lost audio stream
  deliberately leaves no selection. Choose an output before adjusting
  volume again. Task Manager restores nearby rows without interrupting
  search. The process identity check still uses PID and start time.
  Ctrl+1 through Ctrl+6 sort the columns. In Packages, Down or Enter
  selects the first result and Escape clears a search.
* Viewer starts on Fit. Arrows pan, Page Up and Page Down browse, and
  a fresh R rotates. Screenshot keeps arrows for movement and Shift for
  resizing. Escape on the lock screen clears the secret and returns to
  password entry. The greeter's power question starts on Cancel.
* The launcher, power menu, notification titles and native panel actions
  accept prefixes. D remains reserved for Do not disturb in Notifications.
  Tab wraps there, and Home, End and the page keys move through messages.
  Native Super+P reaches panel actions and Shift+F10 opens pin actions.
  Arrows cycle a local switch preview before committing the choice.
* Installer target navigation follows a focused choice and supports Home,
  End, Page Up, Page Down and target prefixes. An unavailable row keeps
  focus on that row. Review starts in the field and requires the exact
  target name. Modifier changes leave focus alone. A scan with no targets
  explains how to retry. Boot details retain profile-specific instructions.

## Hosted checks

Each row describes a targeted test or selected cases from a larger binary.
The builds used xmake with at most two compile jobs, local hosted font and
Wayland dependencies, and the validated x86_64 debug SDK for native clients.
The targeted checks below passed. A scratch xmake project used the current
sources with cached font and Wayland build inputs from adjacent worktrees.
The unit subset had 271 checks and the shell test had 411. The AppKit
symbol test used its existing Python driver. The formatter checked all 47
modified C sources and headers.

| Check | What it exercises |
| --- | --- |
| Selected cases in `unit_tests.c` | Widget traversal, menu opening and repeats, scroll boundaries, Files navigation and errors, Editor open and save failures, Logs filtering, empty content and retry, process disappearance and questions, display trials and audio focus. |
| `files_client_tests` | Real temporary files, a row moved out of the folder, conflict choices, held keys, cancellation, Trash and keyboard alternatives to dragging. |
| `program_tests.c` editing, callbacks and both link question cases | Recent navigation and text input isolation, PTY input, zoom, selection across wide cells, page limits, cancellation and link presentation with mouse reporting on and off. |
| `native_ime_selection` and the native `native_ime_terminal` case | Editor selection and Terminal text-field callbacks with simulated input delivery. |
| `task_client_tests`, process case in `monitor_tests.c` | Client sampling and paste reporting, PID replacement, service removal and empty service controls. |
| Network layout case in `password_tests.c` and `tests/audio/controls.c` | Network tabs and readable IPv6 errors, stream identity and prevention of accidental Master changes. |
| `logs_client_tests` | Client refresh, observation and failure handling. |
| `packages_tests` | Search, missing results, review defaults, focus restoration, password clearing and interruption. |
| `calc_tests`, `viewer_tests`, `shot_client_tests` | Keypad arrows and safe discard, toolbar focus, pan and rotation, empty navigation, screenshot chooser, discard answers and error rendering independent of errno. |
| `appkit_tests`, `ProfileTests.test_appkit_symbols`, `tests/disks/pictures.c` | Escape registration, hidden and disabled buttons, tree navigation, empty and missing About data, SDK symbol inventory and Cancel from the erase review in both languages. |
| `shell_tests` and native and Wayland builds of `desktop_client_tests` | Login, lock, power and launcher movement, notification traversal and launch failures. Native cases also cover panel rows and switch preview cancellation. |
| `tests/setup/pages.c` | Target bounds and focus, no disks, staged language, exact-name review, held Enter and log return with and without fonts. The hosted font build also checks page bounds. |

## Guest checks still needed

Use a keyboard alone through login, lock, first start and install on disposable
media. Check focus rings and clipped text at the smallest display size in
English and Chinese. Exercise actual repeat delivery, IME handoff, clipboard
ownership, remote Alt+Tab routing, panel shortcuts, screenshot grants,
package authorization and live device changes. The standalone Wayland shell still has its own shortcut routing.
Native panel actions require the native desktop. Prefix selection cannot
compose Chinese through the IME. Text fields, Terminal input and Calculator
expressions retain their own typing rules. Help shares Editor's implementation
and did not get a separate launch test.
These hosted cases do not qualify a distribution image or the ten guest
profiles. No guest, sanitizer or full suite was run.
