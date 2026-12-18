# Display names (哄蒙计划)

The project's Chinese name, 哄蒙计划, renders "ObfuscationProject" as a plan
to coax (哄) and hoodwink (蒙). User-visible components follow the joke: by
default every one shows a "fun" name, a pun on its plain name, and the user can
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

Each language puns on its own plain name, so the plain name still shows
through the joke.

| id | Fun (zh / en) | Plain (zh / en) | Origin |
| --- | --- | --- | --- |
| shell | 画皮 / Shell Game | 桌面 / Desktop | 画皮 (Liaozhai: a demon in a painted human skin) for 桌面: the desktop is a painted surface; "Shell Game" puns on the desktop shell and the con trick. |
| installer | 装机 / Setup | 安装器 / Installer | 装机 ("install a machine") also reads 装, "put on an act"; "Setup" is both the installer and a set-up (a frame job). |
| recovery | 回魂模式 / Reincarnation | 恢复模式 / Recovery | 回魂 ("the soul returns") shares 回 with 恢复; "Reincarnation": recovery brings a broken system back in a new body. |
| pkg | 包治百病 / Packacea | 包管理器 / Package Manager | 包治百病 ("cures every ill", a quack's boast) starts with 包, package; "Packacea" = package + panacea. |
| repo | 藏库 / Stash | 软件仓库 / Repository | 藏库 ("hidden store") for 仓库; "Stash": where the goods are kept, out of sight. |
| lockscreen | 障眼屏 / Mock Screen | 锁屏 / Lock Screen | 障眼 ("a blind, sleight of hand") + 屏 for 锁屏; "Mock Screen" rhymes with lock screen. |
| shutdown | 装死 / Play Dead | 关机 / Shut Down | 装死 ("play dead") with the 装 of 哄蒙's play-acting, for 关机; "Play Dead" says the same. |
| terminal | 超级装端 / Fauxminal | 终端 / Terminal | 超级终端 (HyperTerminal) with 装, "to put on airs"; "Fauxminal" = faux + terminal. |
| editor | 被忘录 / Forgetpad | 文本编辑器 / Text Editor | 备忘录 (memo) turned into 被忘录, "a record of what was forgotten"; "Forgetpad" = forget + notepad. |
| files | 文件瞒家 / Fibs | 文件管理器 / Files | 文件管家 (file butler) with 瞒, "to hide"; "Fibs" is "files" with small lies in it. |
| settings | 空治中心 / Upsettings | 设置 / Settings | 控制中心 (control centre) as 空治, "rule by nothing"; "Upsettings": settings that upset. |
| tasks | 任误管理器 / Task Mangler | 任务管理器 / Task Manager | 任务管理器 with 误, "mistake"; "Task Mangler" for Task Manager. |
| logs | 小呓 / Sleeptalk | 日志 / Logs | 呓, talking in one's sleep: what the system mutters while it runs; "Sleeptalk" likewise. |
| statusbar | 装态栏 / Status Bluff | 状态栏 / Status Bar | 状态栏 with 装, "to pretend"; "Status Bluff" for Status Bar. |
| greeter | 哄迎 / Welcon | 欢迎 / Welcome | 欢迎 (welcome) with 哄, the coaxing of 哄蒙; "Welcon" = welcome + con. |
| native | 纯血 / Pureblood | 原生 / Native | The native personality, born of the project's own ABI: pure blood. |
| linux | 混血层 / Halfblood | Linux 兼容层 / Linux Compatibility | The Linux personality, a layer of mixed descent (混血) for 兼容层. |
| session-switch | 溜转 / Slip | 切换会话 / Switch Session | 流转 (to circulate) with 溜, "to slip away"; "Slip": slip out of one session into another. |

## In this branch

wlterm, wledit, wlfiles and wllogs set their window titles from the registry
(the terminal also draws it in its header). The fonts cover every registry
character (tools/build_desktop.py adds them to the CJK subset; 呓 is outside
GB 2312 level 1). Tests: the registry and settings parsing in
tests/desktop/unit_tests.c, `scenario_names` in tests/desktop/run_host_tests.py
and the guest gate's name check (scripts/test_desktop_apps.py), which flips
the setting with desktop-settings and sees the window title change.
