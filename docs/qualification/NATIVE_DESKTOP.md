# Native desktop window handling

## Hosted pixel model

The fixture in `tests/window_compositor/scene_tests.cpp` uses a 1024 × 768
opaque background. A framed 640 × 360 terminal starts at (100, 110).
A framed 420 × 400 picture above it starts at (500, 160). Each row starts
from the same initial scene except the last, which has one full-size picture.
The pointer stays still. The baseline uses the previous drawing and damage
code with the same counters inserted at the visible-piece and opaque-copy
sites. Both runs used the exported x86_64 debug SDK with module ABI 107.

| One frame | Composed before | Composed after | Copied before | Copied after |
| --- | ---: | ---: | ---: | ---: |
| Type, 16 × 20 damage at (80, 64) inside the terminal | 320 | 320 | 320 | 320 |
| Move the terminal 40 right and 30 down | 295,581 | 193,592 | 295,581 | 193,592 |
| Scroll the entire terminal content | 156,000 | 156,000 | 156,000 | 156,000 |
| Replace the full-screen picture | 786,432 | 786,432 | 786,432 | 786,432 |

For these opaque scenes, one visible base copy covers each composed
pixel. The move saves 101,989 pixels (34.5%) by clipping old and new
geometry to visible regions and keeping exposed strips separate. The
other workloads already had tight client damage or needed every pixel.
The display interface still presents 786,432 pixels per successful
primary frame in both versions. This is a separate full-buffer copy.
No physical refresh rates or guest timings were measured.

The model also compares partial redraws against full redraws, including
preview updates and loss of the preview source. It checks odd-sized
mirror scaling, letterboxing, the effect of opaque coverage, mode trials
and the primary presentation retry sequence. The local service run used
anonymous pairs and a simulated listener because the host sandbox denied
socket binding. The shell action model substitutes peer credentials.
Real listener setup and credential delivery remain guest checks.

## Guest checks

- Run the native session on all ten profiles. Verify a newly opened
  program receives focus after the idle panel and after Show desktop.
  Exercise each binding, Alt release and cancellation, input method
  switching, lock, unlock, closing an edited document and switching
  between two windows of the same program. Try the bridge when installed.
- Check the screenshot modes from programs and shell layers. Test a
  cancelled request, lock during the prompt and a request after focus
  has changed. Confirm that a program cannot initiate a capture silently.
- On small and large outputs, inspect both languages, the calendar, pins,
  recent paths containing spaces, volume and network state, focus rings,
  enlarged text, contrast and reduced motion. Test keyboard-only routes,
  moving and pinning windows to desktops, shrinking the desktop count,
  manual minimisation and logout with windows on other desktops.
- Compare the guide and Settings after changing and resetting bindings.
  Inspect live previews, interrupted drags and the distinction between
  suggested zones and service-owned positions.
- With multiple supported displays, check lease turnover, mirror bars,
  size changes and rollback. Compare accepted frame serials, vblank
  completions and `OK_WINDOW_PIXELS` under input load. Check for stale
  pixels after a rejected frame, lock and unlock. Repeat a standalone
  Wayland session to check existing keyboard and shell behaviour.
