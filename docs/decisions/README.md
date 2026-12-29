# Decision records

Short, numbered records of architecture decisions that are not derivable from the
code. Each record states the decision, why, and what it supersedes. A record is
changed only by a later record that supersedes it.

[The running system](../ARCHITECTURE.md) documents implementation status.
For 0011, native windows are the default. The
[Wayland bridge](../../apps/wayland-bridge/README.md) is optional, and the
separate Wayland desktop is still selectable. X11 is a design goal.

| ID | Decision |
| --- | --- |
| [0001](0001-musl-primary-userland.md) | musl over the Linux personality is the primary userland; okcrt shrinks to init/rescue |
| [0002](0002-desktop-moves-to-user-space.md) | The prelinked kernel-space desktop is frozen; the desktop moves to user-space Wayland (Wayland as the native protocol superseded by 0011) |
| [0003](0003-evidence-repository.md) | Qualification evidence lives in ObfuscationEvidence, never in product working trees |
| [0004](0004-busybox-shell-and-utilities.md) | BusyBox 1.37.0 supplies the musl `sh` and utility set; dash and toybox are not ported |
| [0005](0005-package-format.md) | OKPKG packages with an Ed25519-signed repository index; versions switch by one symlink rename on the durable root |
| [0006](0006-desktop-text-stack.md) | FreeType, HarfBuzz and subset Noto Sans / Noto Sans Mono CJK SC are the desktop text stack |
| [0007](0007-display-names.md) | Fun display names (哄蒙计划) by default, plain names as a setting; technical identifiers stay English (amended by 0009 and 0010) |
| [0008](0008-art-direction.md) | 朱印夜墨 art direction; one dependency-free theme header for every desktop surface |
| [0009](0009-plain-names-by-default.md) | Plain app names by default, fun names opt-in; proper names only for platform technology (画皮, 纯血, 混血层; 马良 reserved) (amended by 0010) |
| [0010](0010-root-names.md) | Root names after HarmonyOS (葫芦 / LArk for Ark, the 哄蒙 prefix); no HarmonyOS counterpart, no name; the desktop is just 桌面 |
| [0011](0011-native-window-protocol.md) | The system's own window protocol with a window service in the kernel; composition in user space; Wayland and X11 for foreign programs only |
| [0012](0012-application-sdk.md) | Export a pinned static application SDK for each architecture and mode with one application interface number |
