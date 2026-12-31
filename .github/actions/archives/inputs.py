"""Select only the pinned downloads used by one CI lane."""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path
import sys

import ports

GROUPS = {
    "assets": "wayland harfbuzz noto-sans noto-sans-mono-cjk",
    "desktop": "wayland wayland-protocols pixman libxkbcommon xkeyboard-config freetype harfbuzz unihan jieba",
    "cxx": "musl libstdcxx",
    "native": "freetype harfbuzz unihan jieba",
    "notices": "busybox musl freetype harfbuzz pixman wayland libxkbcommon xkeyboard-config python zlib",
}


def inputs(group):
    descriptors = ports.load()
    errors = ports.validate(descriptors)
    if errors:
        raise ValueError("\n".join(errors))
    if group == "store":
        import build_store
        names = ports.order(descriptors, list(build_store.RECIPES))
    else:
        names = GROUPS[group].split()
    selected = [descriptors[name] for name in sorted(names)]
    if len({port["archive"] for port in selected}) != len(selected):
        raise ValueError("duplicate download destination")
    return selected


def key(selected):
    pins = [[port[k] for k in ("archive", "url", "sha256")] for port in selected]
    return hashlib.sha256(json.dumps(pins).encode()).hexdigest()


if __name__ == "__main__":
    action, group = sys.argv[1:]
    selected = inputs(group)
    directory = Path.home() / ("store-archives" if group == "store" else "desktop-archives")
    if action == "plan":
        print(f"path={directory}")
        print(f"key=archives-{group}-{key(selected)}")
    elif action == "fetch":
        with ThreadPoolExecutor(max_workers=3) as pool:
            for archive in pool.map(lambda port: ports.fetch(port, directory), selected):
                print(archive)
    else:
        raise SystemExit("expected plan or fetch")
