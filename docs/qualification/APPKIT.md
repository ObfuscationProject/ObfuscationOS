# AppKit 1 hosted checks

The x86_64 debug Kernel SDK at module ABI 107 passed the export model.
The C and C++ consumer checks, gallery event replay, application frame
comparison and rootfs staging model are hosted checks. No guest ran.

## Input and painting regressions

The review used the desktop Noto subsets with a scripted window. Each
new case was first run in isolation with the corresponding repair absent.
The assertions failed with the earlier sources. The corrected gallery and
calculator passed together with the C++ consumer and SDK interface checks.

| Hosted check | What it exercises |
| --- | --- |
| `field_arrows`, `fallback_order` | Left, Right and Shift across Latin, Chinese, Hebrew and digits. Visual glyph order across font changes in both base directions, including full-width digits. |
| `field_reset`, `toast_expiry`, `reserved_field` | Replacing a selected field with its own string. A toast deadline and unrelated view changes between input method reservation and commit. |
| `held_button`, `held_selection`, `held_row` | A press or drag survives changes to a different control. Hiding or disabling the control that owns the gesture cancels it. |
| `row_edges`, `menu_edges`, `calc_tests` | A scrolled list's last drawn pixel, blank strip and borders, menu borders and calculator history recall. |
| `tab_edges`, `tree_indent`, `divider_grab`, `overlay_text` | Uneven tab widths, nested disclosure marks, vertical and horizontal divider motion, and pixel placement of RTL messages. |
| `pictures` | The example painter with a 402-pixel clip, a 400-pixel image and a single-row panorama. Padded source storage makes a read past the logical last row visible in the destination without reading outside the allocation. |

The named gallery cases live in `tests/desktop/appkit_tests.c`. Hebrew
checks cover cluster order and movement with the stock fallback glyphs.
Check legibility and input method placement with covering fonts in a guest.

## Native content frames

The comparison used the pre-conversion and current Calculator and Settings
sources with the same host FreeType and HarfBuzz libraries, desktop Noto
subsets and server frame convention. `tests/desktop/appkit_pixels.c`
renders each window before and after one action. It checks control positions
and palette pixels, then prints the toolkit FNV-1a digest over every pixel.
The comparison covered content only. The compositor supplies the title bar.

| Content | Locale | Pixels | Before | After |
| --- | --- | --- | --- | --- |
| Calculator | English | 580 × 390 | cebbedc6 | cebbedc6 |
| Calculator after F2 | English | 580 × 390 | eb25db3c | eb25db3c |
| Settings | English | 440 × 420 | 292d96da | 292d96da |
| Display | English | 440 × 420 | ee3704da | ee3704da |
| Calculator | Chinese | 481 × 361 | 01cfa0b4 | 01cfa0b4 |
| Calculator after F2 | Chinese | 481 × 361 | b0bfa2ce | b0bfa2ce |
| Settings | Chinese | 440 × 420 | c913532f | c913532f |
| Display | Chinese | 440 × 420 | 5256278d | 5256278d |

There are no intended pixel changes to these windows. Compare like builds
when reproducing the check. Other rasterizer and font pins can change text
pixels.

The existing `about` program is a console command. It keeps its output.
The older `docs/gui/screenshots/09-about.png` belongs to the frozen
renderer. The distribution gains a launcher entry and a 472 × 288 native
About window. It uses a server frame, the shared paper palette and Noto
text, the console's three introductory lines, a scrollable release list
with an unavailable message on read failure, and a primary Done button.
These are intentional additions. There was no earlier native About frame.

## Remaining qualification

Build and export all ten profiles. In a clean directory unpack each pinned
SDK, build the [sample project](../APP_SDK.md) and inspect every executable
and store package. Check the distribution link, rootfs and launcher names.
In the native guest install from a trusted test repository and launch
Welcome from the menu. Check About, Calculator entry and history, Settings
navigation and the gallery in both themes. Exercise focus, cancellation,
clipboard transfer between windows, input method composition, drag, scaling
and reduced motion. Switch to RTL, type `版本3发布` and check both arrows
across the digit. Try a native menu border and leave a toast to expire
during composition. Reopen a saved note, browse two pictures, and test UDP
echo success and timeout while interacting with the window. Close during a
pending request. Verify and remove the packages.
