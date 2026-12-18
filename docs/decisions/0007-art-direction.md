# 0007: 朱印夜墨, one theme header for every desktop surface

Date: 2026-12-18. Status: accepted (the project owner approved the art
direction).

## Decision

- **Look:** the desktop uses the "朱印夜墨" (cinnabar seal on night ink)
  direction in docs/design/ART_DIRECTION.md.
- **Layout:** serious layout and renderer-friendly drawing (flat fills,
  1 px lines, rounded rectangles, hard offset shadows; no blur, gradients
  or translucency). The jokes stay in the names, icons and copy.
- **One theme header:** its tokens live in `lib/gui/theme.h`, a
  dependency-free C header. Every desktop application takes its colours
  and metrics from it, with no per-app copies. The compositor's
  server-side decorations, panel and greeter will include the same header.
- **Client chrome:** the toolkit draws the window chrome (title bar with
  focus line, close and minimise, border, status bar) in the client until
  the compositor decorates windows. Corners and window shadows wait for
  the compositor (XRGB surfaces have no alpha).

## Why

One header keeps every surface consistent and makes a colour change one
edit. The renderer rules match what okgui and the compositor can draw
exactly, so the guest gate can lock the look by digest and pixel.

## Consequences

- Every frame digest changed. The reference renderer draws the same
  chrome, and frame reports carry the focus state that the chrome shows.
- No serif CJK face ships, so titles use emboldened sans: a recorded gap.
  The terminal stays at 14 px on the 640x480 gate display.
- Status-bar text uses a darker muted step on aged to keep 4.5:1.
