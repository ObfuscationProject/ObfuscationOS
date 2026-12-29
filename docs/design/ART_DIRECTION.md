# Art direction: 朱印夜墨 (Cinnabar seal on night ink)

Approved by the project owner for the desktop. Decision 0008.

**Tokens:** `lib/gui/theme.h`, the one header every desktop surface
includes:

- the okgui applications, the panel, the greeter and the wallpaper;
- the compositor's server-side decorations and window shadows.

It depends on nothing, so a C or C++ program can include it alone.

## Principles

- **Serious layout.** The jokes live only in the opt-in fun names
  (docs/NAMING.md; plain names are the default, decision 0009), the icon
  details and the copy. No emoji, no gradients.
- **Renderer-friendly.** Use flat fills, 1 px lines, rounded rectangles and
  hard offset shadows: an offset copy of the shape in `shadow`. No blur,
  frosted glass, translucency or alpha gradients.
- **Contrast.** Text stays at 4.5:1 or more against its background
  (checked by `tests/desktop/unit_tests.c`, `test_theme`). Cinnabar on ink
  (3.5:1) is for large text and graphics only.

## Colours

| Token | Hex | Use |
| --- | --- | --- |
| ink | #161A24 | desktop background; borders on paper |
| dai | #222A3C | bars, panels, notifications |
| paper | #F4EEE1 | window body |
| paper-hi | #FFFCF5 | text areas, inputs, lists |
| aged | #E6DCC6 | title bars, status bars, separators |
| aged-line | #CFC3A8 | lines on aged |
| cinnabar | #C8402A | primary accent: seal, close button, primary button, focus |
| gamboge | #E3A93B | highlight on dark: terminal prompt and cursor |
| text | #2A2620 | text on paper |
| muted | #6B6358 | secondary text on paper |
| smoke | #8A8F9C | secondary text on ink |
| line-dark | #3A4358 | lines on ink |
| shadow | #0B0D13 | hard shadows |

Derived roles in `theme.h`:

| Role | Hex | Note |
| --- | --- | --- |
| Unfocused title bar | #D9CFB8 | its text is #4A443A |
| Terminal body | #1B2030 | its text is #E8E2D4 |
| Notification body text | #C9C3B6 | on dai |
| Wallpaper mountain layers | #1C2130, #222A3C | |
| Wallpaper watermark | #2E374C | |
| Status-bar text | #615A4F | muted-on-aged |

Muted on aged is only 4.34:1, so status-bar text uses the darker
muted-on-aged step (5.0:1). It is the one place the build departs from
"12 px muted".

## Type

| Role | Specified | As built |
| --- | --- | --- |
| Titles | heavy serif CJK (Noto Serif SC style) | No serif CJK face ships yet: titles use the UI faces emboldened by FreeType outline emboldening (`gui_open_bold_fonts`). A subset serif face is the open gap. |
| UI | sans (Noto Sans SC), 14-17 px | Noto Sans with Noto Sans Mono CJK SC as its CJK fallback |
| Terminal | monospace, 15 px | Noto Sans Mono CJK SC at 14 px, so that 80 columns fit the 640x480 gate display; `--font-size 15` gives the specified size where it fits |

## Shapes

- Radius: 6 px for controls, 8 px for windows, 12 px for icons at 60 px.
- Spacing: 4 px units, usually 8, 16 or 24.
- Borders: the specified 1.5 px is drawn 2 px for windows and 1 px for
  controls (no fractional pixels without coverage blending). A focused
  control gets a 2 px cinnabar border.
- Hard shadows: 4-6 px for windows (5 in `theme.h`), 3 px for buttons and
  toggles. A pressed button sits on its shadow.

Clients draw into XRGB surfaces without alpha. A window's rounded corners
and its hard shadow therefore belong to the compositor's server-side
decorations, and the client draws a square window with its ink border. The
compositor draws the hard shadow under both kinds of window, unless they are
maximized, and rounds the top corners of its own frames only.

## Windows

- **Title bar:** aged, 32 px high. A focused window has a 3 px cinnabar line
  along its top edge. Unfocused, the bar is #D9CFB8 with #4A443A text.
- **Title:** "<display name> — <document>" in the title face. The document
  is the file name in the editor, the folder in Files, the source in Logs
  and the program's own title in the terminal. The xdg toplevel title stays
  the display name alone.
- **Minimise:** a paper square with an ink border. The compositor hides the
  window until the task list activates it.
- **Close:** a 24 px cinnabar square with a paper "×". It acts like Ctrl+Q,
  so the editor still asks about unsaved changes.
- **Status bar:** aged with a 12 px text line.
- **Focus:** clients learn it from the keyboard focus (wl_keyboard
  enter/leave). Each presented frame reports it (`focus=F`), and the
  reference renderer draws the same state.

## Controls

- **Primary button:** cinnabar fill, bold paper text, ink border, 3 px hard
  shadow. Files' Open and Settings' Done are primary.
- **Secondary button:** paper fill, ink border, 3 px hard shadow.
- **Entry:** paper-hi, ink border, 2 px cinnabar caret.
- **List:** paper-hi. The selection is ink with paper text when the list
  has the focus, aged otherwise.
- **Selected text:** as a list's selection: ink with paper text where the
  keyboard is, aged without the focus. In the terminal the cell's default
  colours swap.
- **Segmented toggle:** the selected segment is ink-filled with bold paper
  text. Settings uses it for the display names (整活名 / 正常名, with
  正常名 selected by default) and the language.

## Terminal

The body is #1B2030 and the text #E8E2D4. The block cursor is gamboge. The
ANSI palette is tuned for night ink: red is cinnabar, yellow gamboge, white
paper-toned.

wlterm gives the shell a gamboge prompt (`PS1` with ANSI yellow) when the
environment sets none. The BusyBox ash prompt marks the two SGR
sequences with `\[` and `\]`. Only the prompt character and space count
towards the line editor's cursor position.

## The shell

Drawn by `wldesktop` and `wlgreeter` (docs/DESKTOP_SHELL.md):

- **Panel:** 34 px of dai along the top edge with an ink lower line. The menu
  button is the seal and 桌面 / Desktop. The active window's button is paper
  with a cinnabar top line; the others are outlined. Date and time at the
  right in one line. The canvas's dock is left out: the launcher and the task
  list already do its work.
- **Launcher, power menu, dialogs:** paper cards with the window's ink border
  and hard shadow. The selection is aged paper in a cinnabar outline.
- **Greeter:** the wallpaper, a large clock, and one paper card with the logo.
  Its corner buttons are dai.
- **Wallpapers:** `mountains` is the night version below; `paper` is the same
  ridges by day in aged paper with a cinnabar sun; `plain` is ink with the
  watermark. The
  ridges scale with the output's width and height, and the moon and the seal
  keep their distance from the corners. The greeter leaves the watermark out,
  since its power buttons are there.

## Tokens for these and later surfaces

- **Notification:** dai background, a 28 px cinnabar seal tile showing 哄, a
  bold title and body text in #C9C3B6.
- **Mode pill:** 纯血 is an ink pill with a cinnabar dot. 混血层 is an
  outline pill with a gamboge dot.
- **Icons:** a paper rounded square (radius 12 at 60 px), 1.5 px ink border
  and 3 px hard shadow. Ink strokes are 1.75 on a 24-unit grid, plus
  exactly one cinnabar stroke, which is the joke:

  | Icon | Joke |
  | --- | --- |
  | terminal | the prompt underline is cinnabar |
  | editor | the last line is broken |
  | files | a closed eye on the folder |
  | tasks | a checklist with a cinnabar ✗ |
  | calc | the last key has slipped sideways, a single cinnabar stroke |
  | screenshot | a smiling eye inside a viewfinder |
  | logs | a speech bubble with a "z" |
  | pkg | a box with a cinnabar medical cross |
  | shutdown | a power symbol with a cinnabar stem |

- **Logo:** a cinnabar rounded square with an inner paper outline, and 哄
  over 蒙 in heavy serif.
- **Wallpaper** (desktop and greeter): flat layered mountains in #1C2130
  and #222A3C over ink, a gamboge crescent moon, and a faint #2E374C seal
  watermark at bottom-right.
- **Copy placeholders:**

  | Where | Text |
  | --- | --- |
  | Search placeholder | 搜索（不保证找得到） |
  | pkg notification | vim 已痊愈，建议多喝热水。 |
  | Greeter | 欢迎回来。先别急着相信我们。 / 宜装忙，忌较真 |

  The editor's save message is "Saved (probably)" (zh: 已保存（大概）). The
  apps' UI strings are English until localisation lands; the names follow
  the locale.

## Verification

- **Hosted:** `test_theme` in `tests/desktop/unit_tests.c` checks the
  contrast of every text pair the apps draw. It also checks the chrome's
  pixels focused and unfocused, rounded boxes and shadows, and the
  segmented toggle. `tests/tools/test_desktop_tools.py` checks two things:
  the token values in `theme.h`, and that no app source carries a colour
  literal (the terminal's ANSI palette excepted).
- **Guest:** `scripts/test_desktop_apps.py` compares every client frame
  with the reference renderer's (digests, and screendumps pixel for
  pixel). On every checkpoint's screendump it also reads the theme's own
  pixels: the ink border, the title bar and focus line for the reported
  focus, the cinnabar close square and the body colour.
