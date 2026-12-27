"""Explore all durable prefixes of the real manager and its recovery to a fixed point."""
import fcntl
import os
import shutil
import subprocess


def image(root):
    return tuple((p.relative_to(root), p.lstat().st_mode & 0o7777,
                  os.readlink(p) if p.is_symlink() else None if p.is_dir() else p.read_bytes())
                 for p in sorted(root.rglob("*")))


def restore(root, state):
    shutil.rmtree(root)
    root.mkdir()
    for name, mode, data in state:
        p = root / name
        if isinstance(data, str):
            p.symlink_to(data)
            continue
        if data is None:
            p.mkdir()
        else:
            p.write_bytes(data)
        p.chmod(mode)


def trace(case, args, repo, submit, *, contend=False, shared=False, exhaust=False, fail=False, **extra):
    """An overlap has just two observable orders. Either process can win the lock.
    Probe both lock classes at every step and real contenders at acquisition."""
    start = image(case.root) if exhaust else None
    allocations = []
    denied = False
    reader, writer = os.pipe()
    command = [case.pkg, "-R", case.root, "-K", case.keys]
    if repo:
        command.extend(("-r", repo))
    command.extend(args)
    env = dict(os.environ, PKG_EVENTS=str(writer), PKG_MODEL_FAST="1", **extra)
    flushes = 0
    fd = os.open(case.root, os.O_RDONLY)
    with os.fdopen(reader, "rb") as events, subprocess.Popen(
            command, env=env, pass_fds=(writer,), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE) as child:
        os.close(writer)
        try:
            while event := events.read(1):
                for mode in (fcntl.LOCK_EX, fcntl.LOCK_SH):
                    if shared and mode == fcntl.LOCK_SH:
                        fcntl.flock(fd, mode | fcntl.LOCK_NB)
                        fcntl.flock(fd, fcntl.LOCK_UN)
                    else:
                        with case.assertRaises(BlockingIOError):
                            fcntl.flock(fd, mode | fcntl.LOCK_NB)
                if event == b"L" and contend:
                    for other in (("install", "greet"), ("recover",), ("list",), ("verify",)):
                        allowed = shared and other[0] in ("list", "verify")
                        result = case.run_pkg(*other, repo=repo, ok=allowed)
                        if not allowed:
                            case.assertIn("lock root", result.stderr)
                if event == b"F":
                    flushes += 1
                if event in (b"I", b"B"):
                    allocations.append(event)
                if event == b"E":
                    denied = True
                if not fail or denied:
                    submit(image(case.root))
                child.stdin.write(b"+")
                child.stdin.flush()
            out, err = child.communicate(timeout=10)
            case.assertEqual(child.returncode, int(fail), (args, extra, out, err))
            if fail:
                case.assertTrue(denied)
        finally:
            os.close(fd)
            if child.poll() is None:
                child.kill()
    if exhaust:
        final = image(case.root)
        # Replay each allocation boundary and cut the error path too.
        for resource, count in (("I", allocations.count(b"I")), ("B", len(allocations))):
            for n in range(1, count + 1):
                restore(case.root, start)
                trace(case, args, repo, submit, fail=True, PKG_DENY=f"{resource}{n}", **extra)
        restore(case.root, final)
    return flushes


def recover_full(case, repo, submit):
    # A zero-block budget also refuses all creates and directory growth.
    start = image(case.root)
    trace(case, ("recover",), repo, submit, PKG_DENY="I1")
    clean = image(case.root)
    restore(case.root, start)
    trace(case, ("recover",), repo, submit, PKG_DENY="B1", PKG_SYNC="unsupported")
    case.assertEqual(image(case.root), clean)


def explore(case):
    # A failed first activation cannot reclaim an already unpacked destination.
    case.run_pkg("install", "greet", repo=case.repo1)
    store = case.root / "var/pkg/store/greet"
    (store / "cur").unlink()
    (case.root / "usr/pkg/bin/greet").unlink()
    before = image(case.root)
    result = case.run_pkg("--fault", "journal", "install", "greet", repo=case.repo1, ok=False)
    case.assertEqual(result.returncode, 99)
    case.run_pkg("recover")
    def without_slot(state):
        return [row for row in state if row[0].as_posix() != "var/pkg/txn"]
    case.assertFalse(case.pending())
    case.assertEqual(without_slot(image(case.root)), without_slot(before))
    restore(case.root, ())

    pending = {}
    seen = {}

    def submit(state, expected):
        if state in seen:
            case.assertEqual(expected, seen[state])
        else:
            seen[state] = expected
            pending[state] = expected

    for args, repo in [(("install", "greet"), case.repo1), (("upgrade",), case.repo2),
                       (("rollback", "greet"), case.repo2), (("upgrade",), case.repo2),
                       (("upgrade",), case.repo3), (("remove", "greet"), case.repo3)]:
        start = image(case.root)
        old = case.state()[:2]
        cuts = []
        flushes = trace(case, args, repo, cuts.append, contend=True, exhaust=True)
        new = case.state()[:2]
        final = image(case.root)

        def cut(state):
            files = {p.as_posix(): data for p, _, data in state}
            committed = (args[0] == "remove" and files.get("var/pkg/txn", b"").startswith(b"OKPKGTXN 2\n+") or
                         files.get("var/pkg/store/greet/cur") == new[0])
            serial = int(files.get("var/pkg/serial", b"0"))
            if committed:
                case.assertEqual(serial, int(dict((p.as_posix(), data) for p, _, data in final)["var/pkg/serial"]))
            submit(state, (new if committed else old, serial))

        for state in cuts:
            cut(state)
        for n in range(1, flushes + 1):
            restore(case.root, start)
            result = case.run_pkg(*args, repo=repo, ok=False, PKG_FAIL_AT=str(n), PKG_MODEL_FAST="1")
            case.assertEqual(result.returncode, 1, result)
            cut(image(case.root))
        restore(case.root, final)

    # Crashing recovery produces more starting states. Equal images have equal successors.
    while pending:
        state, expected = pending.popitem()
        restore(case.root, state)
        recover_full(case, case.repo1, lambda prefix: submit(prefix, expected))
        case.assert_consistent()
        case.assertEqual(case.state()[:2], expected[0])
        serial = case.root / "var/pkg/serial"
        case.assertEqual(int(serial.read_bytes()) if serial.exists() else 0, expected[1])
        case.assertFalse(list(case.root.rglob("*.tmp")))
        if not expected[0][0]:
            case.assertEqual(case.state()[2:], ([], []))
        clean = image(case.root)
        case.run_pkg("recover", PKG_DENY="B1")
        case.assertEqual(image(case.root), clean)
    case.assertGreater(len(seen), 100)


def explore_pairs(case):
    for first, second in ((case.repo1, case.repo2), (case.repo2, case.repo1)):
        restore(case.root, ())
        cuts = set()
        trace(case, ("install", "greet"), first, cuts.add, contend=True)
        cuts.add(image(case.root))
        case.assertGreater(len(cuts), 20)
        for state in cuts:
            restore(case.root, state)
            serial = case.root / "var/pkg/serial"
            floor = int(serial.read_bytes()) if serial.exists() else 0
            cur = case.state()[0]
            stale = second == case.repo1 and floor == 2
            result = case.run_pkg("install", "greet", repo=second, ok=not stale, PKG_MODEL_FAST="1")
            if stale:
                case.assertIn("replayed index", result.stderr)
                case.assertEqual(case.state()[:2], (cur, None))
            else:
                version = "1.0" if second == case.repo1 else "2.0"
                case.assertEqual(case.state()[:2], (version, cur))
                floor = int(version[0])
            case.assertEqual(int(serial.read_bytes()), floor)
            case.assert_consistent()

    restore(case.root, ())
    case.run_pkg("install", "greet", repo=case.repo2)
    before = image(case.root)
    for args in (("list",), ("verify",), ("search",), ("info", "greet")):
        events = []
        trace(case, args, case.repo2, events.append, shared=True, contend=True)
        case.assertEqual(events, [before])
        case.assertEqual(image(case.root), before)


def explore_update(case):
    from test_fetch_output import URL, response
    peer = case.work / "peer"
    peer.mkdir()
    pending = set()
    seen = set()
    for repo in (case.repo1, case.repo2):
        for file in repo.iterdir():
            (peer / file.name).write_bytes(response(file.read_bytes()))
        trace(case, ("update",), URL, pending.add, HTTP_PEER=str(peer), contend=True, exhaust=True)
        if repo == case.repo1:
            case.run_pkg("install", "greet", HTTP_PEER=str(peer))
            case.run_pkg("remove", "greet")
    while pending:
        state = pending.pop()
        if state in seen:
            continue
        seen.add(state)
        restore(case.root, state)
        recover_full(case, case.repo1, pending.add)
        directory = case.root / "var/pkg"
        serial = directory / "serial"
        expected = {serial.read_text().strip()} if serial.exists() else set()
        cache = directory / "cache"
        case.assertEqual({p.name for p in cache.iterdir()} if cache.exists() else set(), expected)
        if expected == {"2"}:
            archive = "greet-1.0.okpkg"
            case.assertEqual((cache / "2" / archive).read_bytes(), (case.repo1 / archive).read_bytes())
        if expected:
            case.assertIn("serial=" + expected.pop(), case.run_pkg("search").stdout)
    case.assertGreater(len(seen), 20)


def explore_download(case):
    from test_fetch_output import URL, response
    peer = case.work / "peer"
    peer.mkdir()
    for file in case.repo2.iterdir():
        (peer / file.name).write_bytes(response(file.read_bytes()))
    case.run_pkg("install", "greet", repo=case.repo1)
    start = image(case.root)
    pending = set()
    for repo in (URL, None):
        restore(case.root, start)
        if not repo:
            case.run_pkg("update", repo=URL, HTTP_PEER=str(peer))
        flushes = trace(case, ("upgrade",), repo, pending.add, contend=True, exhaust=True, HTTP_PEER=str(peer))
        case.assertEqual(case.greet(), "2.0")
        case.assertGreater(flushes, 0)

    seen = set()
    while pending:
        state = pending.pop()
        if state in seen:
            continue
        seen.add(state)
        restore(case.root, state)
        directory = case.root / "var/pkg"
        serial = (directory / "serial").read_text()
        live = case.state()[0]
        recover_full(case, None, pending.add)
        case.assertEqual((directory / "serial").read_text(), serial)
        case.assertEqual(case.state()[:2], (live, "1.0" if live == "2.0" else None))
        case.assert_consistent()
        cache = directory / "cache"
        case.assertEqual({p.name for p in cache.iterdir()} if cache.exists() else set(),
                         {"2"} if serial == "2\n" else set())
        archive = cache / "2/greet-2.0.okpkg"
        if live == "2.0" or archive.exists():
            case.assertEqual(archive.read_bytes(), (case.repo2 / archive.name).read_bytes())
        if serial == "2\n":
            case.assertIn("serial=2", case.run_pkg("search").stdout)
    case.assertGreater(len(seen), 100)
