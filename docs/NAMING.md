# Display names (哄蒙计划)

The project's Chinese name, 哄蒙计划, renders "ObfuscationProject" as a plan
to coax (哄) and hoodwink (蒙). The desktop names things the way HarmonyOS
(鸿蒙) does: applications and system UI show their ordinary names, a few
promoted platform technologies carry proper names, and those proper names
reuse a small set of root names (decisions 0009 and 0010, amending 0007).
The joke names of the applications stay available: the user turns them on
in Settings (整活名). Binaries, commands and code identifiers stay English
technical names (`wlterm`, `wledit`, `pkg`), as AGENTS.md requires; these
names are display strings only.

## When to use a special name

HarmonyOS gives its system apps plain names (设置, 文件管理, 图库; the
desktop is just 桌面) and saves proper names for the platform technology it
promotes. It does not invent a new name for each of those either: it reuses
a few roots. 方舟 / Ark gives ArkTS, ArkUI, ArkCompiler, ArkData, ArkWeb and
ArkGraphics; the 鸿蒙 prefix gives 鸿蒙内核, 鸿蒙智联 and 鸿蒙灵犀. Only a
handful stand alone (仓颉 for the language, 星闪, 小艺). Internal components
get no names at all. This project follows the same rule:

- **No HarmonyOS counterpart, no name.** A component gets a proper name only
  when HarmonyOS has a named counterpart, and the name parodies that
  counterpart. Where the counterpart belongs to a HarmonyOS root family, the
  name takes our matching root (below) instead of a new word.
- **Applications and system UI** (`app`): the plain name is the default. A
  fun name, a pun on the plain name in each language, shows only when the
  user chooses 整活名 in Settings. An app may be plain only: the desktop is
  桌面 / Desktop in both modes, because HarmonyOS's desktop has no name.
  Disks and Clock also keep their plain names in both modes.
- **Promoted platform technology** (`platform`): a proper name, shown as-is
  whether fun names are on or not, in the way 方舟 is not called "the
  compiler". Where a reader needs to know what it is, show the plain
  description next to or after it (葫芦编译器（工具链）, "LArk Compiler
  (toolchain)"); never replace the proper name with it.
- **Reserved** (`reserved`): a platform name kept for a technology that has
  no code yet. It resolves like `platform`; nothing shows it until the
  technology exists.
- **Internal components** (the compositor, IPC, netd, the SDK): no special
  names. They are not in the registry.

An application never becomes `platform` to keep its joke.

## Root names

| Root (zh / en) | HarmonyOS root | Origin |
| --- | --- | --- |
| 葫芦 / LArk | 方舟 / Ark | In the Chinese flood myth Fuxi and Nüwa ride out the deluge in a gourd: 葫芦 is the Chinese ark, and "葫芦里卖的什么药" (what is he selling in that gourd?) is the 哄蒙 question. LArk is "a very 拉 (lame) Ark": always spelled with a capital L and A. |
| 哄蒙 / Obfuscation | 鸿蒙 / Harmony | The project's own name: 鸿 becomes 哄, to coax; in English, Harmony becomes Obfuscation. |

Members, each with the HarmonyOS name it parodies:

| id | Name (zh / en) | HarmonyOS counterpart | Shown |
| --- | --- | --- | --- |
| okgui | 葫芦UI / LArkUI | 方舟UI框架 / ArkUI | Registry entry |
| toolchain | 葫芦编译器 / LArk Compiler | 方舟编译器 / ArkCompiler | Registry entry |
| kernel | 哄蒙内核 / Obfuscation Kernel | 鸿蒙内核 / HarmonyOS kernel | Registry entry |

A future component whose counterpart carries one of these roots takes ours
(ArkTS, ArkData, ArkWeb; 鸿蒙智联, 鸿蒙灵犀), and only when it exists. The
names that stand alone keep standing alone: 纯血 and 混血层 parody the
pure-blood and Android-compatible eras of HarmonyOS, and 马良, reserved for
the graphics API, parodies ArkGraphics but stays outside the LArk family,
the way 仓颉 sits outside Ark.

## Registry

`apps/gui/names/names.tsv`, staged as `/usr/share/okgui/names.tsv`: one line
per component, six tab-separated fields: id, kind, name zh, name en, plain
zh, plain en. For an `app` the name fields are its fun name and the plain
fields its plain name; for a `platform` or `reserved` entry the name fields
are the proper name and the plain fields its description. A plain-only
`app` (the desktop, Disks, Clock or Music) repeats its plain name in the name fields, so it reads
the same in both modes; the parser needs no special case. okgui reads it
(`gui_display_name`, `gui_display_name_as`, `gui_display_description`,
`gui_name_kind_of`; lib/gui/names.c). The panel and launcher
resolve system names through this registry. The greeter uses it for the
lock screen. The Installer and About windows use their own app entries.
An entry alone does not imply a window or a launcher.

## Store applications

[Store launcher entries](PACKAGES.md#store-launcher-entries) provide
`NAME_EN` and `NAME_ZH` directly. The desktop uses the label for the
current language in the launcher and program notices. Both plain and fun
modes keep that label. The package ID, launcher ID, command, icon and
window app ID never select a system name. Only image entries use
`NAME_KEY`. Installing a package leaves the registry unchanged.

## Settings

The system file is `/etc/okgui/settings.conf`. Ordinary users overlay
`$HOME/.config/okgui/settings.conf` and write there. Root writes the system
file. Tests can select a single file with `$OKGUI_SETTINGS`. Each setting
uses `key = value`.

- `names = plain | fun`: plain is the default, also when the file is
  absent. `fun` swaps every `app` name for its
  fun name; `platform` names do not change;
- `locale = zh | en`: absent, the system's file decides, then `$LANG` (`zh*` is
  zh, else en). Settings calls that "Auto".

The Settings window (`wlsettings`) offers Fun / Plain (整活名 / 正常名).
Plain is selected by default. Its own title follows the choice at once ("Settings",
or "Upsettings" with fun names). `desktop-settings names plain|fun` and
`desktop-settings locale zh|en|auto` change one setting at a time.
`desktop-settings show` prints the settings and `desktop-settings name ID`
reports the resolved name of one registry entry. Both
writers take an exclusive `flock` on the persistent sibling `settings.conf.lock`
before reading the current file. The native desktop also uses this lock
to apply an individual shortcut, accessibility, desktop count or pin
edit to the latest saved values. Writers validate the resulting names
and locale under the lock. A malformed retained value fails the save with
`EINVAL` and leaves the file intact. Updating the malformed key itself
can repair it. Writers hold the lock until the new file and its directory
are on the disk. Exit releases the lock even if a writer dies during the
save. Settings refuses final symbolic links. The writer syncs a temporary
file, publishes with a hard link for a new name or a checked rename for an
existing file, then syncs the directory. The window reports a conflict if a
program that ignores the lock changed the destination during the write. A
check followed by a rename cannot exclude interference by foreign programs.
The panel follows changes. Reopen other applications to pick up the new
language and names.

## Platform names

| id | Kind | Name (zh / en) | Description (zh / en) | HarmonyOS counterpart | Origin |
| --- | --- | --- | --- | --- | --- |
| kernel | platform | 哄蒙内核 / Obfuscation Kernel | 内核 / Kernel | 鸿蒙内核 | The 哄蒙 prefix for 鸿蒙: ObfuscationKernel, the kernel the system runs on. |
| okgui | platform | 葫芦UI / LArkUI | 界面工具包 / UI toolkit | ArkUI | The LArk root for Ark: okgui, the toolkit every desktop window is drawn with. |
| toolchain | platform | 葫芦编译器 / LArk Compiler | 工具链 / Toolchain | ArkCompiler (方舟编译器) | The LArk root for Ark: SysToolchain, the compilers the system is built with. |
| native | platform | 纯血 / Pureblood | 纯血原生模式 / Pureblood native mode | 纯血鸿蒙 (HarmonyOS NEXT) | The native personality, born of the project's own ABI: pure blood. |
| linux | platform | 混血层 / Halfblood | 混血层 Linux 模式 / Halfblood Linux mode | the Android-compatible HarmonyOS before NEXT | The Linux personality, a layer of mixed descent (混血) over the native kernel. |
| maliang | reserved | 马良 / Maliang | 马良图形接口 / Maliang graphics API | ArkGraphics | 神笔马良, the boy whose magic brush makes whatever he paints real: the name for the project's own graphics API. A standalone name, as 仓颉 is. Reserved: no code yet. |

## Application names

| id | Kind | Plain, the default (zh / en) | Fun, opt-in (zh / en) | Origin of the fun name |
| --- | --- | --- | --- | --- |
| clock | app | 时钟 / Clock | none (plain only) | Use the same name in the panel calendar and launcher. |
| disks | app | 磁盘 / Disks | none (plain only) | Use the same name in Help and in the launcher. |
| desktop | app | 桌面 / Desktop | none (plain only) | No fun name and no proper name: HarmonyOS's desktop is just 桌面 (decision 0010). |
| installer | app | 安装器 / Installer | 装机 / Setup | 装机 ("install a machine") also reads 装, "put on an act"; "Setup" is both the installer and a set-up (a frame job). |
| recovery | app | 恢复模式 / Recovery | 回魂模式 / Reincarnation | 回魂 ("the soul returns") shares 回 with 恢复; "Reincarnation": recovery brings a broken system back in a new body. |
| pkg | app | 软件包管理器 / Package Manager | 包治百病 / Packacea | 包治百病 means “cures every ill” and begins with 包 (package). Packacea combines package and panacea. |
| repo | app | 软件仓库 / Repository | 藏库 / Stash | 藏库 ("hidden store") for 仓库; "Stash": where the goods are kept, out of sight. |
| lockscreen | app | 锁屏 / Lock Screen | 障眼屏 / Mock Screen | 障眼 ("a blind, sleight of hand") + 屏 for 锁屏; "Mock Screen" rhymes with lock screen. |
| shutdown | app | 关机 / Shut Down | 装死 / Play Dead | 装死 ("play dead") with the 装 of 哄蒙's play-acting, for 关机; "Play Dead" says the same. |
| terminal | app | 终端 / Terminal | 超级装端 / Fauxminal | 超级终端 (HyperTerminal) with 装, "to put on airs"; "Fauxminal" = faux + terminal. |
| editor | app | 文本编辑器 / Text Editor | 被忘录 / Forgetpad | 备忘录 (memo) turned into 被忘录, "a record of what was forgotten"; "Forgetpad" = forget + notepad. |
| files | app | 文件管理器 / Files | 文件瞒家 / Fibs | 文件管家 (file butler) with 瞒, "to hide"; "Fibs" is "files" with small lies in it. |
| about | app | 关于 / About | 关羽 / About Time | 关羽 sounds like 关于. “About Time” plays on the window title. |
| help | app | 帮助 / Help | 帮帮忙 / Help Desk | 帮帮忙 asks for a hand. The desktop has its own help desk. |
| settings | app | 设置 / Settings | 空治中心 / Upsettings | 控制中心 (control centre) as 空治, "rule by nothing"; "Upsettings": settings that upset. |
| tasks | app | 任务管理器 / Task Manager | 任误管理器 / Task Mangler | 任务管理器 with 误, "mistake"; "Task Mangler" for Task Manager. |
| calc | app | 计算器 / Calculator | 鸡算器 / CalcYouLater | 鸡 (chicken) sounds like 计 in 计算器. “Calc you later” plays on “catch you later”. |
| screenshot | app | 截图 / Screenshot | 截胡 / Screen Snatch | 截胡 means snatching a win in mahjong and shares 截 with 截图. Screen Snatch plays on grabbing a screen. |
| viewer | app | 图片查看器 / Picture Viewer | 图谋不轨 / Picture Fewer | 图 (picture) starts 图谋不轨 (up to no good). “Fewer” rhymes with “Viewer” and promises fewer pictures. |
| music | app | 音乐 / Music | none (plain only) | |
| logs | app | 日志 / Logs | 小呓 / Sleeptalk | 呓, talking in one's sleep: what the system mutters while it runs; "Sleeptalk" likewise. |
| statusbar | app | 状态栏 / Status Bar | 装态栏 / Status Bluff | 状态栏 with 装, "to pretend"; "Status Bluff" for Status Bar. |
| greeter | app | 欢迎 / Welcome | 哄迎 / Welcon | 欢迎 (welcome) with 哄, the coaxing of 哄蒙; "Welcon" = welcome + con. |
| session-switch | app | 切换会话 / Switch Session | 溜转 / Slip | 流转 (to circulate) with 溜, "to slip away"; "Slip": slip out of one session into another. |

Each language puns on its own plain name, so the plain name still shows
through the joke.

## Window titles and checks

wlterm, wledit, wlfiles, wllogs, wlshot, wlcalc, wlclock, wlabout, wlviewer, wlmusic, wlpkg, wldisks, wltasks, wlinstall and wlsettings set their window titles from
the registry (the terminal also draws it in its header). The fonts cover
every registry character (tools/build_desktop.py adds them to the CJK
subset; a name outside GB 2312 needs no other step). Tests:

- `test_names` in tests/desktop/unit_tests.c: plain without a settings
  file, platform names the same in both styles, the desktop, Clock and Disks plain only,
  every entry in zh and en;
- the registry's kinds and fields, the plain-only desktop, Clock and Disks, the 葫芦 / LArk
  entries and their capitalization, and the absence of the removed desktop
  name in tests/tools/test_desktop_tools.py;
- `scenario_names` and `scenario_settings` in tests/desktop/run_host_tests.py;
- the guest gate (scripts/test_desktop_apps.py): a fresh install's terminal
  is "Terminal"; Settings turns fun names on ("Upsettings", then a new
  terminal is "Fauxminal"), the choice survives a power cut, and Settings
  turns them off again ("Terminal").
