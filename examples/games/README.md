# Paper games

These are three independent store packages. Copy this directory to build
them against application interface 1. They have no image targets, shared
runtime files or external artwork. They use the desktop's English or
Chinese setting at launch.

| Command | Play | Score |
| --- | --- | --- |
| `paper-mines` | Open all 71 safe squares on a 9 by 9 board. The first opening protects its neighborhood. A number counts neighboring mines. | One point per safe square. A win scores 200 minus the number of opening moves. |
| `paper-pairs` | Slide the whole board. Equal tiles combine once per turn. Reach 2048 and keep going if you like. | Sum of the values created by merges. |
| `paper-klondike` | Build down in alternating colors. Only kings start empty columns. Build each suit up from its ace in the top row. | Ten points per card on the foundations. Finishing adds 500 minus the move count, with a minimum bonus of zero. |

**N** or **New** starts another game. **U** or **Undo** backs up as many
as 256 turns in Pairs and Klondike, including tile placement, returning
the waste to the stock in its original order and turning over cards.
In Mines, toggle a misplaced flag off. Opening a square is final.

- **Mines** — Click, or use arrows and Enter. Right-click or press F to flag.
  For a single-button pointer, toggle Flag mode with M or the button.
  Open an exposed number again to open its neighbors when the flag count
  matches. Incorrect flags can cost the game.
- **Ink Pairs** — Drag across the board, click a direction button, or use
  arrows or WASD. A move that changes nothing consumes no turn.
- **Klondike** — Click the stock or press D to draw one card or recycle
  the waste. Click the first card of a run, then the destination. Right-click
  or press F to send a top card to its foundation. Cards can also return
  from foundations. With the keyboard, move between piles with Left and Right.
  Up moves deeper into a face-up run, then to the top row. Down reverses
  that direction. Enter picks up or drops, Esc cancels. R or Retry repeats
  the displayed deal. New chooses another of 128 tested shuffles.

Each window keeps its own best score in `$HOME/.org.example.GAME.score`,
where GAME is `mines`, `pairs` or `klondike`. It reads before replacing a
record, using the SDK's private document API. The best includes moves
subsequently undone. It is saved on New or exit and when a finishing move
sets a record. With no writable home you can still play. The status
**Local only** indicates that the file could not be read or written.

## Build and check

Set the profile's SDK path, manifest pin, architecture, mode and toolchain
as in the [SDK guide](../../docs/APP_SDK.md). Set `OK_APP_PPC_CLANG` only
for PowerPC. Run these commands from a standalone copy of this directory.
The output path separates architectures and modes. Repeat for each desired
export. The game sources need only the C SDK.

```sh
nice -n 10 xmake build -P . -j2
out="build/$OK_APP_ARCH/$OK_APP_MODE"
sdk() { python3 -IB "$OK_APP_SDK/tools/app_sdk.py" --interface 1 "$@"; }
for game in mines pairs klondike; do
    sdk check "$out/bin/paper-$game"
    sdk pkg inspect "$out/repo/paper-$game-1.0$(sdk pkg extension)"
done
```

Use the [signing procedure](../../docs/APP_SDK.md#check-and-sign-a-repository)
with `$out` in place of `build`. Keep private producer records and signing
keys outside the repository. Install from a trusted signed snapshot using
the package manager. A new snapshot needs a fresh output directory.

Run the hosted rules tests without a desktop or cross compiler from the OS root.

```sh
PYTHONPATH=tests/tools nice -n 10 python3 -B -m unittest test_app_sdk.GameTests
```

The same test in a standalone copy is built with
`nice -n 10 cc -std=c11 -Wall -Wextra -Werror tests.c mines.c pairs.c klondike.c -o games-test`.
Run `./games-test` on the host. It checks random play, invariants, undo
history and complete playthroughs of every supplied Klondike deal. Its
player uses only legal moves, with no access to face-down values when
choosing a move.

## SDK notes

The shared window uses the public okgui event loop and canvas. The games
install no timers, workers or animation callbacks. The same board geometry
drives drawing and hit testing. Each game has a separate rules translation
unit with no window or file dependencies.

AppKit's scroll painter lacks public callbacks for the custom surface's
raw keys and pointer events. Exposing those would require decisions about
focus, capture, cancellation and keyboard navigation. These windows use
`gui_window_handlers` directly. The xmake rule supports built-in launcher
icons. These examples use the toolkit's code-drawn application icon.
Custom package icons would need an asset staging step.

The SDK's maintenance `window-probe --app` starts an application as uid
1000 without creating a home for it. To check scores there, give uid 1000
a writable directory with searchable parents and pass its absolute path
as `HOME` to the probe. A normal desktop login supplies the user's home.
