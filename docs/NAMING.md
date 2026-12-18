# Display names (哄蒙计划)

The project's Chinese name, 哄蒙计划, renders "ObfuscationProject" as a plan
to coax (哄) and hoodwink (蒙). The desktop names things the way HarmonyOS
(鸿蒙) does: applications and system UI show their ordinary names, and only
a few promoted platform technologies carry proper names (decision 0008,
amending 0006). The joke names of the applications stay available: the user
turns them on in Settings (整活名). Binaries, commands and code identifiers
stay English technical names (`wlterm`, `wledit`, `pkg`), as AGENTS.md
requires; these names are display strings only.

## When to use a special name

HarmonyOS gives its system apps plain names (设置, 文件管理, 图库) and saves
proper names for the platform technology it promotes: 方舟 (Ark) for the
compiler and runtime, 仓颉 for the language, 星闪 for the short-range radio,
小艺 for the assistant, 超级终端 for device pairing. Internal components get
no names at all. This project follows the same rule:

- **Applications and system UI** (`app`): the plain name is the default. A
  fun name, a pun on the plain name in each language, exists for every one
  and shows only when the user chooses 整活名 in Settings.
- **Promoted platform technology** (`platform`): a proper name, shown as-is
  whether fun names are on or not, in the way 方舟 is not called "the
  compiler". Where a reader needs to know what it is, show the plain
  description next to or after it (画皮桌面, "Shell Game desktop"); never
  replace the proper name with it.
- **Reserved** (`reserved`): a platform name kept for a technology that has
  no code yet. It resolves like `platform`; nothing shows it until the
  technology exists.
- **Internal components** (the compositor, IPC, the toolchain, netd, the
  SDK): no special names. They are not in the registry.

A new special name needs a promoted, user-visible technology behind it; an
application never becomes `platform` to keep its joke.

## Registry

`apps/gui/names/names.tsv`, staged as `/usr/share/okgui/names.tsv`: one line
per component, six tab-separated fields: id, kind, name zh, name en, plain
zh, plain en. For an `app` the name fields are its fun name and the plain
fields its plain name; for a `platform` or `reserved` entry the name fields
are the proper name and the plain fields its description. okgui reads it
(`gui_display_name`, `gui_display_name_as`, `gui_display_description`,
`gui_name_kind_of`; lib/gui/names.c); the compositor's window titles, a
future panel and About show what the clients ask for. Components owned by
other branches (the compositor's desktop shell, installer, pkg, lock screen,
greeter) have entries here and consume them when their owners wire them in.
The English fun names are provisional; changing one is a data edit.

## Settings

`/etc/okgui/settings.conf` (`$OKGUI_SETTINGS` in tests), `key = value`:

- `names = plain | fun`: plain is the default, also when the file is
  absent (a fresh install has none). `fun` swaps every `app` name for its
  fun name; `platform` names do not change;
- `locale = zh | en`: absent, `$LANG` decides (`zh*` is zh, else en).

The Settings window (`wlsettings`) offers 整活名 / 正常名 with 正常名
selected by default; its own title follows the choice at once ("Settings",
or "Upsettings" with fun names). `desktop-settings names plain|fun`,
`desktop-settings locale zh|en|auto` and `desktop-settings show` do the same
from the command line. Either replaces the file durably (temporary file,
fsync, rename, directory fsync), so the choice survives a power cut. Other
applications read the settings when they start: a running window keeps its
title until it is restarted. `desktop-settings name ID` prints a name as the
current settings resolve it, with its kind.

## Platform names

| id | Kind | Name (zh / en) | Description (zh / en) | Origin |
| --- | --- | --- | --- | --- |
| shell | platform | 画皮 / Shell Game | 画皮桌面 / Shell Game desktop | 画皮 (Liaozhai: a demon in a painted human skin): the desktop shell is a painted surface over the system; "Shell Game" puns on the desktop shell and the con trick. |
| native | platform | 纯血 / Pureblood | 纯血原生模式 / Pureblood native mode | The native personality, born of the project's own ABI: pure blood. |
| linux | platform | 混血层 / Halfblood | 混血层 Linux 模式 / Halfblood Linux mode | The Linux personality, a layer of mixed descent (混血) over the native kernel. |
| maliang | reserved | 马良 / Maliang | 马良图形接口 / Maliang graphics API | 神笔马良, the boy whose magic brush makes whatever he paints real: the name for the project's own graphics API. Reserved: no code yet. |

## Application names

| id | Kind | Plain, the default (zh / en) | Fun, opt-in (zh / en) | Origin of the fun name |
| --- | --- | --- | --- | --- |
| installer | app | 安装器 / Installer | 装机 / Setup | 装机 ("install a machine") also reads 装, "put on an act"; "Setup" is both the installer and a set-up (a frame job). |
| recovery | app | 恢复模式 / Recovery | 回魂模式 / Reincarnation | 回魂 ("the soul returns") shares 回 with 恢复; "Reincarnation": recovery brings a broken system back in a new body. |
| pkg | app | 包管理器 / Package Manager | 包治百病 / Packacea | 包治百病 ("cures every ill", a quack's boast) starts with 包, package; "Packacea" = package + panacea. |
| repo | app | 软件仓库 / Repository | 藏库 / Stash | 藏库 ("hidden store") for 仓库; "Stash": where the goods are kept, out of sight. |
| lockscreen | app | 锁屏 / Lock Screen | 障眼屏 / Mock Screen | 障眼 ("a blind, sleight of hand") + 屏 for 锁屏; "Mock Screen" rhymes with lock screen. |
| shutdown | app | 关机 / Shut Down | 装死 / Play Dead | 装死 ("play dead") with the 装 of 哄蒙's play-acting, for 关机; "Play Dead" says the same. |
| terminal | app | 终端 / Terminal | 超级装端 / Fauxminal | 超级终端 (HyperTerminal) with 装, "to put on airs"; "Fauxminal" = faux + terminal. |
| editor | app | 文本编辑器 / Text Editor | 被忘录 / Forgetpad | 备忘录 (memo) turned into 被忘录, "a record of what was forgotten"; "Forgetpad" = forget + notepad. |
| files | app | 文件管理器 / Files | 文件瞒家 / Fibs | 文件管家 (file butler) with 瞒, "to hide"; "Fibs" is "files" with small lies in it. |
| settings | app | 设置 / Settings | 空治中心 / Upsettings | 控制中心 (control centre) as 空治, "rule by nothing"; "Upsettings": settings that upset. |
| tasks | app | 任务管理器 / Task Manager | 任误管理器 / Task Mangler | 任务管理器 with 误, "mistake"; "Task Mangler" for Task Manager. |
| logs | app | 日志 / Logs | 小呓 / Sleeptalk | 呓, talking in one's sleep: what the system mutters while it runs; "Sleeptalk" likewise. |
| statusbar | app | 状态栏 / Status Bar | 装态栏 / Status Bluff | 状态栏 with 装, "to pretend"; "Status Bluff" for Status Bar. |
| greeter | app | 欢迎 / Welcome | 哄迎 / Welcon | 欢迎 (welcome) with 哄, the coaxing of 哄蒙; "Welcon" = welcome + con. |
| session-switch | app | 切换会话 / Switch Session | 溜转 / Slip | 流转 (to circulate) with 溜, "to slip away"; "Slip": slip out of one session into another. |

Each language puns on its own plain name, so the plain name still shows
through the joke.

## In this branch

wlterm, wledit, wlfiles, wllogs and wlsettings set their window titles from
the registry (the terminal also draws it in its header). The fonts cover
every registry character (tools/build_desktop.py adds them to the CJK
subset; 呓 is outside GB 2312 level 1). Tests:

- `test_names` in tests/desktop/unit_tests.c: plain without a settings
  file, platform names the same in both styles, every entry in zh and en;
- the registry's kinds and fields in tests/tools/test_desktop_tools.py;
- `scenario_names` and `scenario_settings` in tests/desktop/run_host_tests.py;
- the guest gate (scripts/test_desktop_apps.py): a fresh install's terminal
  is "Terminal"; Settings turns fun names on ("Upsettings", then a new
  terminal is "Fauxminal"), the choice survives a power cut, and Settings
  turns them off again ("Terminal").
