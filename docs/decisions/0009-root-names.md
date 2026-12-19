# 0009: Root names after HarmonyOS; no name for the desktop

Date: 2026-12-18. Status: accepted (the project owner's direction of
2026-12-18). Amends 0006 and 0008.

## Decision

- **Copy how HarmonyOS names things.** HarmonyOS reuses a few root names
  across many components: 方舟 / Ark gives ArkTS, ArkUI, ArkCompiler, ArkData,
  ArkWeb and ArkGraphics; the 鸿蒙 prefix gives 鸿蒙内核, 鸿蒙智联 and
  鸿蒙灵犀. Not every component gets a name. A component gets a proper name
  only when it has a HarmonyOS counterpart, and the name parodies that
  counterpart: **no HarmonyOS counterpart, no name.**
- **画皮 is removed.** The desktop is just 桌面 / Desktop: no proper name and
  no fun name, because HarmonyOS's desktop has none. The registry's `shell`
  platform entry becomes the plain-only app entry `desktop`
  (桌面 / Desktop in both modes; the name fields repeat the plain fields).
- **The Ark-family root is 葫芦 in Chinese and `LArk` in English.** LArk
  means "a very 拉 (lame) Ark"; it is always spelled with a capital L and a
  capital A. New platform entries:
  - `okgui`: 葫芦UI / LArkUI (parodies ArkUI), described as 界面工具包 /
    UI toolkit;
  - `toolchain`: 葫芦编译器 / LArk Compiler (parodies ArkCompiler), described
    as 工具链 / Toolchain;
  - `kernel`: 哄蒙内核 / Obfuscation Kernel (parodies 鸿蒙内核; the
    project's English joke is Harmony → Obfuscation), described as 内核 /
    Kernel.

  They are in the registry before any UI shows them (About and the boot
  screen are the expected consumers).
- **The other proper names stand:** 纯血 / Pureblood and 混血层 / Halfblood
  for the personalities, and 马良 reserved for the graphics API. 马良
  parodies ArkGraphics but stays a separate proper name, the way 仓颉 sits
  outside the Ark family. The applications keep their plain default and
  their opt-in fun names (0008).

## Why

The project owner asked for HarmonyOS's own pattern: a few roots reused
across the platform rather than a fresh name for every component, and a
look at what the original calls a component before naming it. HarmonyOS's desktop
has no name, so ours has none either; 画皮 had no counterpart to parody.
葫芦 is the Chinese ark (Fuxi and Nüwa ride out the flood in a gourd, and
"what is he selling in that gourd?" is the 哄蒙 question); LArk is the
owner's English pun.

## Consequences

- The registry has 22 entries: five `platform`, one `reserved`, sixteen
  `app` of which one (`desktop`) is plain only. The parser is unchanged; the
  plain-only convention is data.
- Every character of the new names is in GB 2312 level 1, so the CJK font
  subset's code points are unchanged.
- docs/NAMING.md lists the roots with their HarmonyOS counterparts. A new
  proper name names its counterpart, and takes our root when the
  counterpart carries one.
- Tests check that the removed name is gone and that LArk keeps its
  capitalization.
