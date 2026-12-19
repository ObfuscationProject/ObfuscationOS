# 0005: FreeType, HarfBuzz and subset Noto fonts for the desktop text stack

Date: 2026-12-17. Status: accepted.

## Decision

- The desktop applications (WT3.3, docs/DESKTOP_APPS.md) render text with
  FreeType 2.14.3 (rasterization) and HarfBuzz 15.1.0 (shaping), both built
  from their pinned archives into static musl libraries by
  `tools/build_desktop.py` (`ports/freetype`, `ports/harfbuzz`).
- The font set is Noto Sans Regular (UI, hinted TrueType) with Noto Sans Mono
  CJK SC Regular (OpenType CFF) as its fallback; the terminal uses the
  monospaced CJK face alone, whose Latin glyphs are exactly half the width of
  its ideographs (`ports/noto-sans`, `ports/noto-sans-mono-cjk`).
- Both fonts are subset at build time by a host build of the same pinned
  HarfBuzz (hb-subset): Noto Sans to Latin-1, Latin Extended-A and common
  punctuation (47,788 bytes); the CJK face to ASCII, Latin-1, punctuation,
  box drawing, CJK symbols, kana, fullwidth forms and the 3,755 GB 2312
  level-1 hanzi, keeping only the `ccmp`, `kern`, `mark` and `mkmk` layout
  closures (4,703 glyphs, 1,028,124 bytes instead of 16,393,784).
- No other font stack is ported: no fontconfig (two fixed files under
  `/usr/share/fonts/okgui`), no ICU or FriBidi yet (left-to-right runs only),
  no xkbcommon yet (the compositor announces no keymap).

## Licence review

| Component | Licence | Result |
| --- | --- | --- |
| FreeType 2.14.3 | FTL or GPL-2.0-or-later (dual) | The distribution elects GPL-2.0-or-later: the programs that link it are GPL-3.0 distribution code. `LICENSE.TXT`, `docs/FTL.TXT` and `docs/GPLv2.TXT` are staged under `/usr/share/licenses/freetype`. Only the TrueType, CFF, SFNT, PSAux, PSHinter, PSNames and smooth modules are compiled; the BDF/PCF drivers (X11-style licences) are not. |
| HarfBuzz 15.1.0 | MIT-Modern-Variant ("Old MIT") | Compatible with GPL-3.0; `COPYING` is staged under `/usr/share/licenses/harfbuzz`. Linked statically into wlterm and wledit; the host-only subsetter is never shipped. |
| Noto Sans (monthly release 2026.12.01) | OFL-1.1, no Reserved Font Name | Fonts are data shipped next to the programs (OFL section 2 allows bundling). The subset is a Modified Version; its name table (copyright, family) is kept. `LICENSE` is staged under `/usr/share/licenses/noto-sans`. |
| Noto Sans Mono CJK SC 2.004 | OFL-1.1, Reserved Font Name "Source" | The subset keeps the family name "Noto Sans Mono CJK SC", which does not use the Reserved Font Name; the name table's copyright is kept. `LICENSE` is staged under `/usr/share/licenses/noto-sans-mono-cjk`. |
| Source Han Sans | OFL-1.1, Reserved Font Name "Source" | Not selected: the same glyphs as Noto Sans CJK, without a monospaced variant for the terminal grid. |
| WenQuanYi Micro Hei, Unifont | Apache-2.0 or GPL-3.0 with font exception; GPL-2.0+ with font exception / OFL | Not selected: less complete hinting and outlines (Unifont is a bitmap design), and no maintained release matching Noto's coverage. |

## Why

FreeType and HarfBuzz are the reference implementations every Linux desktop
uses; the plan (docs/PLAN.md WT3.3, docs/plans/DESKTOP_APPS.md G05) names
them. HarfBuzz is C++ but needs no C++ runtime: compiled without exceptions,
RTTI or thread-safe statics it references only libc and one libgcc helper,
so it links into static musl programs today, before the hosted libstdc++
(WT3.1) merges. A monospaced CJK face gives the terminal exact double-width
cells; one family for UI fallback and terminal keeps one CJK file on disk.
Subsetting keeps the root image small (the full CJK face alone would be half
of the 32 MiB journalled root).

## Consequences

- All four inputs are pinned by SHA-256 in their port descriptors and checked
  independently (FreeType: Alpine's SHA-512; HarfBuzz: the GitHub release
  digest and Alpine's SHA-512; fonts: git blob SHA-1 at the release tag).
- Text outside the subset renders as the CJK face's `.notdef` box. Extending
  coverage means editing the code point sets in `tools/build_desktop.py` and
  accepting the larger image.
- Bidirectional text, complex-script line breaking and input methods are
  later increments; the toolkit shapes left-to-right runs.
