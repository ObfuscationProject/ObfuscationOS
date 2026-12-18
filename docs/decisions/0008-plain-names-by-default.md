# 0008: Plain names by default; proper names only for platform technology

Date: 2026-12-18. Status: accepted (the project owner's direction of
2026-12-18). Amends 0006.

## Decision

- Applications and system UI show their **plain** names by default:
  终端 / Terminal, 设置 / Settings, 文件管理器 / Files, and so on. Their
  fun names (超级装端 / Fauxminal, 空治中心 / Upsettings …) stay in the
  registry and show only when the user chooses 整活名 in Settings
  (`names = fun`). A fresh install, which has no settings file, shows plain
  names.
- Each registry entry has a kind. `app`: plain by default, fun as an
  opt-in. `platform`: a proper name for a promoted platform technology,
  shown as-is in both modes, with a plain description for places that need
  one (画皮桌面). `reserved`: a platform name for a technology that has no
  code yet.
- The platform names are 画皮 (the desktop shell), 纯血 (native mode) and
  混血层 (Linux mode). 马良 is reserved for the project's own graphics API.
- The Settings window's toggle keeps both modes with 正常名 selected by
  default, saves durably, and its title follows the choice ("Settings",
  "Upsettings").
- 0006 otherwise stands: one registry, zh and en for every name, technical
  identifiers in English.

## Why

The project owner asked for the HarmonyOS pattern: HarmonyOS names its
system apps plainly (设置, 文件管理) and gives proper names only to the
platform technology it promotes (方舟, 仓颉, 星闪, 小艺, 超级终端). Plain
defaults keep the desktop usable for anyone who does not know the joke;
the joke remains one switch away, and the few proper names carry the
project's identity where a name is earned.

## Consequences

- The registry gains a kind column (six fields). `gui_display_name` ignores
  the style for `platform` and `reserved` entries; `names = plain` is the
  default in okgui, `desktop-settings` and `wlsettings`.
- Every window title on a fresh install changes (for example "Terminal"
  instead of "Fauxminal"), so the gate's expected titles and the
  checkpoints' frames change with them.
- A new special name needs a promoted, user-visible technology behind it
  (docs/NAMING.md, "When to use a special name").
