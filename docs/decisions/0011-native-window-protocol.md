# 0011: Our own window protocol; Wayland and X11 are for foreign programs

Date: 2026-12-22. Status: accepted (the project owner's decision of
2026-12-22). The design is [NATIVE_WINDOWS](../plans/NATIVE_WINDOWS.md).
Supersedes the choice of Wayland in 0002 and in DESKTOP_APPS.md G03.

## Decision

- **The system's own programs use our own window protocol.** The kernel's window
  service holds windows, stacking, focus, input routing, shared window buffers
  and the lock, as `win32k.sys` does on Windows.
- **Pixels are composed in user space**, as `dwm.exe` does. The compositor stays
  an unprivileged process that can fail and be started again.
- **Wayland and X11 are compatibility layers** for third-party programs. They
  are clients of the window service, installed separately; the base system does
  not link libwayland.

## Why

0002 moved the desktop out of the kernel because applications were not isolated
there. That reason stands: applications stay processes. But 0002 also made a
foreign protocol the native one. The project wants its own system interface,
and a part of the GUI in the kernel, where input and screen ownership already
are.

## Consequences

- The Kernel's rule "basic GUI" now includes the window service. `src/gui` stays
  the rescue GUI and is not extended.
- 0002 still holds for the prelinked desktop: `modules/system-gui` stays frozen.
- `lib/gui` hides the protocol from programs, so they change little; only the
  library and the input method speak Wayland today.
- The Wayland desktop keeps shipping until the native one passes the same gate
  on all ten profiles.
