# Decision records

Short, numbered records of architecture decisions that are not derivable from the
code. Each record states the decision, why, and what it supersedes. A record is
changed only by a later record that supersedes it.

| ID | Decision |
| --- | --- |
| [0001](0001-musl-primary-userland.md) | musl over the Linux personality is the primary userland; okcrt shrinks to init/rescue |
| [0002](0002-desktop-moves-to-user-space.md) | The prelinked kernel-space desktop is frozen; the desktop moves to user-space Wayland |
| [0003](0003-evidence-repository.md) | Qualification evidence lives in ObfuscationEvidence, never in product working trees |
| [0004](0004-busybox-shell-and-utilities.md) | BusyBox 1.37.0 supplies the musl `sh` and utility set; dash and toybox are not ported |
| [0005](0005-package-format.md) | OKPKG packages with an Ed25519-signed repository index; versions switch by one symlink rename on the durable root |
| [0005](0005-desktop-text-stack.md) | FreeType, HarfBuzz and subset Noto Sans / Noto Sans Mono CJK SC are the desktop text stack |
| [0006](0006-display-names.md) | Fun display names (哄蒙计划) by default, plain names as a setting; technical identifiers stay English (amended by 0008 and 0009) |
| [0007](0007-art-direction.md) | 朱印夜墨 art direction; one dependency-free theme header for every desktop surface |
| [0008](0008-plain-names-by-default.md) | Plain app names by default, fun names opt-in; proper names only for platform technology (画皮, 纯血, 混血层; 马良 reserved) (amended by 0009) |
| [0009](0009-root-names.md) | Root names after HarmonyOS (葫芦 / LArk for Ark, the 哄蒙 prefix); no HarmonyOS counterpart, no name; the desktop is just 桌面 |
