# AppKit 1 hosted checks

The x86_64 debug Kernel SDK at module ABI 107 passed the export model.
The C and C++ consumer checks, gallery event replay, application frame
comparison and rootfs staging model are hosted checks. No guest ran.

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
and reduced motion. Reopen a saved note, browse two pictures, and test UDP
echo success and timeout while interacting with the window. Close during a
pending request. Verify and remove the packages.
