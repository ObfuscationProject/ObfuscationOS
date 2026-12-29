#!/usr/bin/env python3
"""Install one signed store package, exercise it across a reboot and remove it (scope=hardware)."""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "scripts"), str(ROOT / "tools")]

import build_store  # noqa: E402
import okpkg  # noqa: E402
from test_durable_ext4 import debugfs, fsck  # noqa: E402
from test_packages import Guest, PROMPT  # noqa: E402
from test_python_package import DISK_BYTES, add_files  # noqa: E402


def verify_record(output, name, version):
    prefix = re.escape(f"OK_PKG_VERIFY name={name} version={version} ")
    if not re.search(rf"^{prefix}checked=[1-9][0-9]* result=ok\r?$", output, re.M):
        raise RuntimeError(f"package verification failed: {output}")


def result_lines(g, command, *expected):
    output = g.run(command, refused=["Error", "traceback"])
    if any(line not in output.splitlines() for line in expected):
        raise RuntimeError(f"missing result for {command!r}: {output}")


def sqlite(g: Guest, reboot: bool):
    if not reboot:
        result_lines(g, "sqlite3 /var/store.db 'create table t(n); begin; insert into t values(7); commit; "
                     "begin; insert into t values(9); rollback; select sum(n)*6 from t;'", "42")
    else:
        result_lines(g, "sqlite3 /var/store.db 'pragma integrity_check; select sum(n)*8 from t;'", "ok", "56")


def lua(g: Guest, reboot: bool):
    if not reboot:
        g.run("""lua -e 'local f=assert(io.open("/var/store.lua","w")) f:write("print(6*7)") f:close() print(_VERSION)'""",
              ["Lua 5.4"], ["error", "traceback"])
        g.run("luac -o /var/store.luac /var/store.lua", refused=["luac:"])
    else:
        result_lines(g, "lua /var/store.luac", "42")
        result_lines(g, """lua -e 'print(utf8.len("test")*math.max(3,7))'""", "28")


def nano(g: Guest, reboot: bool):
    if reboot:
        g.run("cat /var/store.txt", ["saved-by-nano"])
        g.run("nano --version", ["GNU nano"])
        return

    def send(keys, marker):
        start = len(g.serial)
        g.process.stdin.write(keys)
        g.process.stdin.flush()
        g.wait_for(lambda: marker in g.serial[start:])

    send(b"nano -I -t /var/store.txt\n", b"GNU nano")
    send(b"saved-by-nano\x18", PROMPT)
    g.run("cat /var/store.txt", ["saved-by-nano"])


NEOVIM_SCRIPT = ROOT / "tests/store/neovim.lua"
NEOVIM_RESULTS = ("NVIM lua and parsers ok", "NVIM job ok", "NVIM terminal ok", "NVIM health ok")
NEOVIM_ARGS = ["--clean", "-i", "NONE", "-n", "-c", 'echo "NVIM" . "READY"']
NEOVIM_KEYS = b"isaved-by-nvim\x1b:wq\r"


def neovim(g: Guest, reboot: bool):
    if reboot:
        result_lines(g, "cat /var/nvim.txt", "saved-by-nvim")
        g.run("nvim --version", ["NVIM v0.13.0", "Lua 5.1"])
        return
    result_lines(g, "nvim --headless --clean -i NONE -l /srv/neovim.lua", *NEOVIM_RESULTS)
    # The shell echo cannot satisfy the concatenated marker from the embedded server.
    start = len(g.serial)
    command = "nvim " + " ".join(NEOVIM_ARGS[:-1]) + " '" + NEOVIM_ARGS[-1] + "' /var/nvim.txt"
    g.process.stdin.write((command + "\n").encode())
    g.process.stdin.flush()
    g.wait_for(lambda: b"NVIMREADY" in g.serial[start:] or PROMPT in g.serial[start:])
    if b"NVIMREADY" not in g.serial[start:] or PROMPT in g.serial[start:]:
        raise RuntimeError("Neovim TUI exited before editing")
    g.process.stdin.write(NEOVIM_KEYS)
    g.process.stdin.flush()
    g.wait_for(lambda: PROMPT in g.serial[start:])
    if b"written" not in g.serial[start:] or b"E1568:" in g.serial[start:]:
        raise RuntimeError("Neovim TUI startup or write failed")
    result_lines(g, "cat /var/nvim.txt", "saved-by-nvim")


def mbedtls(g: Guest, reboot: bool):
    g.run("https-fetch --check", ["TLS and CA bundle ready"])
    if not reboot:
        g.run("https-fetch http://example.org/ /var/downgrade", ["usage: https-fetch"], ["download complete"])


def pace_files(package):
    build = package.parent.parent
    manifest = json.loads((build / "manifest.json").read_text())
    if manifest["package"]["sha256"] != hashlib.sha256(package.read_bytes()).hexdigest():
        raise ValueError("PACE checks belong to a different package")
    files = {}
    for name in ("pace-tests", "certs/ca.pem", "certs/localhost.pem", "certs/localhost-key.pem"):
        path = build / "checks" / name
        if hashlib.sha256(path.read_bytes()).hexdigest() != manifest["checks"][name]:
            raise ValueError(f"changed PACE fixture {name}")
        files["/srv/pace/" + name] = path
    return files


def pace(g: Guest, reboot: bool):
    g.run("paced --features", ['"crypto":"openssl"', '"http1","tls","http2","http3","dns"'])
    result_lines(g, "paced check -c /var/pkg/store/pace/cur/files/share/pace/static.toml", "configuration OK")
    result_lines(g, "pace-get", "Hello from /PACE")
    if reboot:
        return
    cases = ("OS backend", "OS reactor fairness", "due timers make progress while ready work is queued",
             "cross-thread posts are not lost", "sleepers cancelled out of order leave surviving timers intact",
             "poller respects its output span and one-shot delivery",
             "network-order octets produce owned addresses and preserve mapped IPv6",
             "TCP binary roundtrip and ownership", "short-read rearm*", "stop cancels pending accept",
             "stop cancels pending read", "socket close cancels pending read", "UDP IPv4 round trip",
             "OS WebSocket", "OS TLS", "OS echo")
    markers = {"OS WebSocket": ["WebSocket verified"], "OS TLS": ["TLS verified"], "OS echo": ["100 echoes verified"]}
    for case in cases:
        output = g.run(f"/srv/pace/pace-tests --no-colors -tc='{case}'",
                       ["[doctest] Status: SUCCESS!", *markers.get(case, [])])
        if not re.search(r"test cases:\s+1 \|\s+1 passed \| 0 failed", output):
            raise RuntimeError(f"expected one passing PACE case for {case}: {output}")


def git(g: Guest, reboot: bool):
    if not reboot:
        result_lines(g, "git init -q /var/source && echo tracked >/var/source/file && "
                     "git -C /var/source add file && git -C /var/source -c user.name=Store "
                     "-c user.email=store@example.invalid commit -qm store-commit && echo committed", "committed")
        result_lines(g, "git -C /var/source --no-pager log -1 --format=%s", "store-commit")
        result_lines(g, "git clone --no-local -q /var/source /var/copy && echo cloned", "cloned")
    result_lines(g, "git -C /var/copy --no-pager log -1 --format=%s", "store-commit")
    result_lines(g, "cat /var/copy/file", "tracked")


def curl(g: Guest, reboot: bool):
    g.run("curl -V", ["mbedTLS/", "https"])
    result_lines(g, "/srv/store-peer curl", "curl-ok!", "store peer passed")


def tmux(g: Guest, reboot: bool):
    command = "env SHELL=/bin/sh tmux -L store -f /dev/null"
    result_lines(g, f"{command} new-session -d -s check 'sleep 300' && "
                 f"{command} split-window -d -t check 'sleep 300' && "
                 f"{command} display-message -p -t check '#{{window_panes}}'", "2")
    result_lines(g, f"{command} kill-server && echo stopped", "stopped")


def less(g: Guest, reboot: bool):
    if not reboot:
        g.run("echo pager-content >/var/page")
    result_lines(g, "/srv/store-peer pager-content less -X /var/page", "store peer passed")


def make(g: Guest, reboot: bool):
    if not reboot:
        g.run(r"printf 'all:\n\t@test -t 1 && echo built-in-pty\n' >/var/Makefile")
    result_lines(g, "/srv/store-peer built-in-pty make -f /var/Makefile", "store peer passed")


def tree(g: Guest, reboot: bool):
    if not reboot:
        g.run("mkdir -p /var/branch/leaf && touch /var/branch/leaf/file")
    result_lines(g, "tree -if --noreport /var/branch", "/var/branch/leaf/file")


def htop(g: Guest, reboot: bool):
    # Filter to the parent so the check needs a process row, even on a busy system.
    result_lines(g, "sh -c 'exec /srv/store-peer store-peer htop -d 10 -p $$'", "store peer passed")


def tcc(g: Guest, reboot: bool):
    if not reboot:
        g.run("echo '#include <stdio.h>' >/var/check.c")
        g.run("""echo 'int main(void) { printf("linked=%d", 6*7); putchar(10); return 0; }' >>/var/check.c""")
        result_lines(g, "tcc -run /var/check.c && echo ran", "linked=42", "ran")
        result_lines(g, "tcc -o /var/linked /var/check.c && echo compiled", "compiled")
    result_lines(g, "/var/linked && echo executed", "linked=42", "executed")


def store_peer(build, arch):
    manifest = json.loads((build / "manifest.json").read_bytes())
    peer = build / "programs/store-peer"
    if manifest["architecture"] != arch or hashlib.sha256(peer.read_bytes()).hexdigest() != manifest["store_peer_sha256"]:
        raise ValueError("wrong or changed store test peer")
    return peer


CHECKS = {"git": (git, ["bin/git"]), "curl": (curl, ["bin/curl"]), "tmux": (tmux, ["bin/tmux"]),
          "less": (less, ["bin/less"]), "make": (make, ["bin/make"]), "tree": (tree, ["bin/tree"]),
          "htop": (htop, ["bin/htop"]), "tcc": (tcc, ["bin/tcc"]),
          "neovim": (neovim, ["bin/nvim"]), "pace": (pace, ["bin/pace-get", "bin/paced"]),
          "mbedtls": (mbedtls, ["bin/https-fetch"]),
          "nano": (nano, ["bin/nano"]), "sqlite": (sqlite, ["bin/sqlite3"]),
          "lua": (lua, ["bin/lua", "bin/luac"])}


def admit(path, arch):
    info = okpkg.parse(path.read_bytes())
    name = info["name"]
    if (info["arch"] != arch or info["layout"] != "store" or name not in CHECKS
            or (name in build_store.RECIPES and arch not in build_store.RECIPES[name].offered)
            or info["exports"] != CHECKS[name][1] or path.name != okpkg.package_filename(name, info["version"])):
        raise ValueError("wrong store package, architecture, exports or filename")
    return info


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", choices=okpkg.ARCHES, required=True)
    for option in ("qemu", "kernel", "rootfs", "packages-build", "package", "out"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--timeout", type=float, default=600)
    args = parser.parse_args()
    info = admit(args.package, args.arch)
    name, version = info["name"], info["version"]
    args.out.mkdir(parents=True, exist_ok=False)
    summary = {"scope": "hardware", "platform": "qemu", "arch": args.arch, "package": name,
               "version": version, "result": "fail"}
    with tempfile.TemporaryDirectory(prefix="ok-store-") as directory:
        disk, repo = Path(directory) / "disk.img", Path(directory) / "repo"
        shutil.copy2(args.rootfs, disk)
        with disk.open("r+b") as image:
            image.truncate(max(args.rootfs.stat().st_size, DISK_BYTES))
        subprocess.run(["resize2fs", str(disk)], check=True, capture_output=True)
        repo.mkdir()
        shutil.copyfile(args.package, repo / args.package.name)
        okpkg.write_index(repo, args.arch, 1, okpkg.read_secret(args.packages_build / "key/signing.key"))
        files = {f"/srv/store/{p.name}": p for p in sorted(repo.iterdir())}
        if name in ("curl", "less", "make", "htop"):
            files["/srv/store-peer"] = store_peer(args.packages_build, args.arch)
        if name == "neovim":
            files["/srv/neovim.lua"] = NEOVIM_SCRIPT
        if name == "pace":
            files.update(pace_files(args.package))
        add_files(disk, files)
        try:
            for phase in ("install", "reboot"):
                g = Guest(args, disk, args.out / f"{phase}.log")
                try:
                    g.boot()
                    if phase == "install":
                        g.run(f"pkg --records -r /srv/store install {name}",
                              [f"OK_PKG op=install name={name} version={version}"])
                    CHECKS[name][0](g, phase == "reboot")
                    if phase == "reboot":
                        verify_record(g.run("pkg --records verify"), name, version)
                        g.run(f"pkg --records remove {name}", [f"OK_PKG op=remove name={name} version={version}"])
                        g.run("pkg --records list", refused=[f"OK_PKG_LIST name={name} "])
                    g.run("sync", ["Filesystem synchronized"])
                finally:
                    g.kill()
                fsck(disk, phase)
            for export in info["exports"]:
                if "Inode:" in debugfs(disk, f"stat /usr/pkg/{export}"):
                    raise RuntimeError(f"export survived removal: {export}")
            summary["result"] = "pass"
        finally:
            (args.out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(f"PASS scope=hardware arch={args.arch} {name}={version} install,reboot,verify,remove")


if __name__ == "__main__":
    main()
