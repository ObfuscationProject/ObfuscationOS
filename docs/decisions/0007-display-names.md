# 0007: Fun display names by default, plain names as a setting

Date: 2026-12-18. Status: accepted (decided by the project owner).

## Decision

- Every user-visible component has two display names, a fun one in the
  spirit of the project's Chinese name 哄蒙计划 and a plain one, each in
  Chinese and English, kept in one data file (`apps/gui/names/names.tsv`,
  staged as `/usr/share/okgui/names.tsv`; docs/NAMING.md lists them with
  their origins).
- Fun names are the default. `names = plain` in `/etc/okgui/settings.conf`
  (set by Settings, or by `desktop-settings` until Settings exists) switches
  to plain names; the UI locale picks zh or en.
- Binaries, commands, packages and code identifiers keep English technical
  names. Display names never appear in paths, protocols or APIs.

## Why

The joke is part of the project's identity, but a user who wants a task
manager called "Task Manager" must be able to have one. One registry keeps
every surface (window titles, panel, About, installer) consistent and makes a
name change a data edit.

## Consequences

- The CJK font subset includes every registry character.
- Components on other branches read the registry when their owners wire it
  in; until then they show their own titles.
- The English fun names are provisional and may change without a code
  change.
