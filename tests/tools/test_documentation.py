"""Local inline links, images and ATX headings used by the repository manuals."""
from collections import Counter
from pathlib import Path
import re
import sys
import unittest
from unittest.mock import Mock
from urllib.parse import unquote

ROOT = Path(__file__).resolve().parents[2]
INDEX = ROOT / "docs/README.md"
sys.path.insert(0, str(ROOT / "tools"))
import build_store  # noqa: E402
import kernel_sdk  # noqa: E402
import stage_rootfs  # noqa: E402


def documents():
    yield from ROOT.glob("*.md")
    for folder in ("apps", "compat", "config", "docs", "drivers", "examples", "external", "lib", "modules",
                   "ports", "protocols", "scripts", "sdk", "tests", "toolchains", "tools", "xmake"):
        yield from (ROOT / folder).rglob("*.md")


def prose(path):
    fence = None
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if fence:
            if line.strip() == fence:
                fence = None
        elif match := re.match(r" {0,3}(`{3,}|~{3,})", line):
            fence = match[1]
        else:
            yield number, line


def links(path):
    for number, line in prose(path):
        for match in re.finditer(r'\]\((?:<([^>]*)>|([^\s)]*))(?:\s+"[^"]*")?\)', line):
            yield number, match[1] if match[1] is not None else match[2]


def headings(path):
    anchors = set()
    for _, line in prose(path):
        match = re.match(r"^#{1,6}\s+(.+)", line)
        if match:
            title = re.sub(r"\[([^]]+)\]\([^)]+\)", r"\1", match[1])
            base = re.sub(r"[^\w -]", "", title.strip().lower()).replace(" ", "-")
            anchor, count = base, 0
            while anchor in anchors:
                count += 1
                anchor = f"{base}-{count}"
            anchors.add(anchor)
    return anchors


def broken_link(source, link):
    if link.startswith(("https://", "http://", "mailto:")):
        return False
    name, _, fragment = link.partition("#")
    target = (source.parent / unquote(name)).resolve() if name else source
    # The plans also cite files in the independent kernel checkout.
    if target.is_relative_to(ROOT.parent / "ObfuscationKernel"):
        return False
    if not link or not target.is_relative_to(ROOT) or not target.exists():
        return True
    return bool(fragment and target.suffix == ".md" and unquote(fragment) not in headings(target))


class DocumentationTests(unittest.TestCase):
    def test_links(self):
        errors = [f"{path.relative_to(ROOT)}:{number}: {link}" for path in documents()
                  for number, link in links(path) if broken_link(path, link)]
        self.assertEqual(errors, [])

    def test_index_covers_each_manual_once(self):
        entries = [(INDEX.parent / name.partition("#")[0]).resolve() for _, name in links(INDEX)]
        manuals = [path for path in documents() if path != INDEX]
        manuals.extend((ROOT / "docs/plans/contracts").rglob("*.json"))
        manuals.extend([ROOT / "config/release-readme.txt", ROOT / "apps/gui/samples/README.txt"])
        self.assertEqual(Counter(entries), Counter(manuals))

    def test_link_syntax(self):
        path = Mock()
        path.read_text.return_value = (
            '[Help](missing.md) ![screen](gone.png "caption")\n'
            '[Guide](<a file.md#title>) [empty]()\n'
            '```text\n[example](ignore.md)\n```\n'
        )
        self.assertEqual(list(links(path)), [(1, "missing.md"), (1, "gone.png"), (2, "a file.md#title"), (2, "")])

    def test_architecture_tables(self):
        guide = (ROOT / "docs/ARCHITECTURE.md").read_text(encoding="utf-8")
        for profile, triple in kernel_sdk.ARCH_TRIPLES.items():
            self.assertIn(f"| {profile} | {triple} |", guide)
        config = (ROOT / "config/services-desktop.conf").read_bytes()
        services = stage_rootfs.desktop_service_config(config, True, "native")
        for line in services.decode("ascii").splitlines():
            if line.startswith("service "):
                _, name, _, program, _, uid, gid = line.split()
                rows = [row for row in guide.splitlines() if row.startswith(f"| `{name}`,")]
                self.assertEqual(len(rows), 1, name)
                self.assertIn(Path(program).name, rows[0])
                self.assertEqual(uid, gid)
                self.assertIn("root" if uid == "0" else uid, rows[0].split("|")[1])

    def test_desktop_abi(self):
        guide = (ROOT / "docs/NATIVE_IME.md").read_text(encoding="utf-8")
        self.assertIn(f"module ABI {kernel_sdk.MODULE_ABI}", guide)
        self.assertIn(f"integer values {kernel_sdk.MODULE_ABI} and {kernel_sdk.WINDOW_VERSION}", guide)

    def test_store_fetch_roots(self):
        guide = (ROOT / "docs/STORE.md").read_text(encoding="utf-8")
        roots = re.search(r"for name in \$\(python3 -B tools/ports.py order ([^)]+)\)", guide)
        self.assertIsNotNone(roots)
        self.assertCountEqual(roots[1].split(), build_store.RECIPES.keys())

    def test_missing_file_and_fragment(self):
        self.assertTrue(broken_link(INDEX, "missing-handbook.md"))
        self.assertTrue(broken_link(INDEX, "gui/screenshots/missing.png"))
        self.assertTrue(broken_link(INDEX, ""))
        self.assertTrue(broken_link(INDEX, "DESKTOP_APPS.md#missing-section"))
        self.assertTrue(broken_link(INDEX, "#missing-section"))
        self.assertFalse(broken_link(INDEX, "DESKTOP_APPS.md#native-programs"))
        self.assertFalse(broken_link(INDEX, "../apps/gui/entries/help.desktop"))
