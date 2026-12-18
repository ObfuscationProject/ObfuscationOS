# Display names (哄蒙计划)

The project's Chinese name, 哄蒙计划, renders "ObfuscationProject" as a plan
to coax (哄) and hoodwink (蒙). User-visible components follow the joke: by
default every one shows a "fun" name, a pun or a stratagem, and the user can
switch to plain names (decision 0006). Binaries, commands and code
identifiers stay English technical names (`wlterm`, `wledit`, `pkg`), as
AGENTS.md requires; these names are display strings only.

## Registry

`apps/gui/names/names.tsv`, staged as `/usr/share/okgui/names.tsv`: one line
per component, five tab-separated fields: id, fun zh, fun en, plain zh,
plain en. okgui reads it (`gui_display_name`, lib/gui/names.c); the
compositor's window titles, a future panel and About show what the clients
ask for. Components owned by other branches (the compositor's desktop shell,
installer, pkg, lock screen, greeter) have entries here and consume them when
their owners wire them in. The English fun names are provisional; changing
one is a data edit.

## Settings

`/etc/okgui/settings.conf` (`$OKGUI_SETTINGS` in tests), `key = value`:

- `names = fun | plain`: fun is the default (also when the file is absent);
- `locale = zh | en`: absent, `$LANG` decides (`zh*` is zh, else en).

`desktop-settings names fun|plain`, `desktop-settings locale zh|en|auto` and
`desktop-settings show` change and show it until the Settings app exists;
the file is replaced durably (temporary file, fsync, rename, directory
fsync). Applications read the settings when they start: a running window
keeps its title until it is restarted (no live update yet).
`desktop-settings name ID` prints a name as the current settings resolve it.

## Names and where they come from

| id | Fun (zh / en) | Plain (zh / en) | Origin |
| --- | --- | --- | --- |
| shell | 画皮 / Painted Skin | 桌面 / Desktop | Pu Songling's Liaozhai tale of a ghost in a painted human skin: a desktop is a painted surface over the system. |
| installer | 无中生有 / Ex Nihilo | 安装器 / Installer | Stratagem 7 of the Thirty-Six, "make something from nothing": a system on an empty disk. |
| recovery | 还魂模式 / Revenant | 恢复模式 / Recovery | Stratagem 14, 借尸还魂, "borrow a corpse to return the soul": revive a broken install. |
| pkg | 暗度 / Smuggler | 包管理器 / Package Manager | Stratagem 8, 暗度陈仓, "secretly cross at Chencang": software comes in quietly. |
| repo | 陈仓 / Depot | 软件仓库 / Repository | The other half of 暗度陈仓: the place the packages come from. |
| lockscreen | 空城计 / Empty Fort | 锁屏 / Lock Screen | Zhuge Liang's Empty Fort Strategy (stratagem 32): an open-looking screen that holds the gate. |
| shutdown | 走为上 / Retreat | 关机 / Shut Down | Stratagem 36, "when all else fails, retreat". |
| terminal | 超级装端 / Poser | 终端 / Terminal | 超级终端 (HyperTerminal) with 装, "to put on airs". |
| editor | 被忘录 / Amnesia | 文本编辑器 / Text Editor | 备忘录 (memo) turned into "a record of what was forgotten". |
| files | 文件瞒家 / Stash | 文件管理器 / Files | 文件管家 (file butler) with 瞒, "to hide". |
| settings | 空治中心 / Unruly | 设置 / Settings | 控制中心 (control centre) as "a centre of empty rule". |
| tasks | 任误管理器 / Shrug | 任务管理器 / Task Manager | 任务管理器 with 误, "mistake". |
| logs | 小呓 / Babble | 日志 / Logs | 呓, talking in one's sleep: what the system mutters. |
| statusbar | 装态栏 / Bluff | 状态栏 / Status Bar | 状态栏 with 装, "to pretend". |
| greeter | 哄迎 / Coax | 登录 / Login | 欢迎 (welcome) with 哄, the first character of 哄蒙. |
| native | 纯血 / Pureblood | 原生 / Native | The native personality, born of the project's own ABI. |
| linux | 混血层 / Halfblood | Linux 兼容层 / Linux Compatibility | The Linux personality: a layer of mixed descent. |
| session-switch | 溜转 / Slip | 切换会话 / Switch Session | 流转 (to circulate) with 溜, "to slip away". |

## In this branch

wlterm, wledit, wlfiles and wllogs set their window titles from the registry
(the terminal also draws it in its header). The fonts cover every registry
character (tools/build_desktop.py adds them to the CJK subset; 呓 is outside
GB 2312 level 1). Tests: the registry and settings parsing in
tests/desktop/unit_tests.c, `scenario_names` in tests/desktop/run_host_tests.py
and the guest gate's name check (scripts/test_desktop_apps.py), which flips
the setting with desktop-settings and sees the window title change.
