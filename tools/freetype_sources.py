"""How this repository builds FreeType (ports/freetype), for the desktop
toolkit (tools/build_desktop.py) and the compositor's window titles
(tools/build_compositor.py): the modules, their sources and what is switched
off."""
from __future__ import annotations

from pathlib import Path

SOURCES = ["src/base/ftsystem.c", "src/base/ftinit.c", "src/base/ftdebug.c", "src/base/ftbase.c",
           "src/base/ftbbox.c", "src/base/ftbitmap.c", "src/base/ftglyph.c", "src/base/ftmm.c",
           "src/truetype/truetype.c", "src/cff/cff.c", "src/sfnt/sfnt.c", "src/smooth/smooth.c",
           "src/psaux/psaux.c", "src/pshinter/pshinter.c", "src/psnames/psnames.c"]
MODULES = [("FT_Driver_ClassRec", "tt_driver_class"), ("FT_Driver_ClassRec", "cff_driver_class"),
           ("FT_Module_Class", "psaux_module_class"), ("FT_Module_Class", "psnames_module_class"),
           ("FT_Module_Class", "pshinter_module_class"), ("FT_Module_Class", "sfnt_module_class"),
           ("FT_Renderer_Class", "ft_smooth_renderer_class")]
# ftoption.h lines switched off: no zlib/LZW (no compressed fonts or WOFF),
# no SVG hooks, no environment properties (the same rendering everywhere),
# no Mac resource forks, no incremental loading.
OFF = ["#define FT_CONFIG_OPTION_ENVIRONMENT_PROPERTIES", "#define FT_CONFIG_OPTION_USE_LZW",
       "#define FT_CONFIG_OPTION_USE_ZLIB", "#define FT_CONFIG_OPTION_MAC_FONTS",
       "#define FT_CONFIG_OPTION_GUESSING_EMBEDDED_RFORK", "#define FT_CONFIG_OPTION_INCREMENTAL",
       "#define FT_CONFIG_OPTION_SVG"]
CFLAGS = ["-std=gnu99", "-O2", "-DFT2_BUILD_LIBRARY", "-Wno-unused-parameter"]


def config(tree: Path, generated: Path) -> None:
    """ftoption.h and ftmodule.h into generated/freetype/config, which comes
    before the tree's include directory."""
    target = generated / "freetype/config"
    target.mkdir(parents=True)
    text = (tree / "include/freetype/config/ftoption.h").read_text()
    for line in OFF:
        if text.count(line) != 1:
            raise ValueError(f"ftoption.h: expected exactly one '{line}'")
        text = text.replace(line, "/* tools/freetype_sources.py: off */ /* " + line + " */")
    (target / "ftoption.h").write_text(text)
    (target / "ftmodule.h").write_text("/* Written by tools/freetype_sources.py. */\n" + "".join(
        f"FT_USE_MODULE( {kind}, {name} )\n" for kind, name in MODULES))
