"""What a Python program may expect of the system, one line of result per check.

Runs inside the guest with the installed interpreter (scripts/test_python_package.py):

  CHECK <name> <seconds> ok|FAIL <detail>
  CHECKS passed=<n> failed=<n>
"""
import os
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import traceback

results = {"ok": 0, "FAIL": 0}


def check(function):
    start = time.monotonic()
    try:
        value, state = function(), "ok"
    except BaseException as error:
        where = traceback.extract_tb(error.__traceback__)[-1]
        value, state = f"{type(error).__name__}: {error} at {os.path.basename(where.filename)}:{where.lineno}", "FAIL"
    results[state] += 1
    print(f"CHECK {function.__name__} {time.monotonic() - start:.2f} {state}{'' if value is None else f' {value}'}",
          flush=True)
    return function


work = tempfile.mkdtemp()


def path(name):
    return os.path.join(work, name)


@check
def identity():
    assert sys.platform == "linux" and os.uname().sysname == "Linux"
    return f"{sys.version.split()[0]} {os.uname().machine}"


@check
def library():
    import argparse, array, ast, bisect, csv, dataclasses, datetime, decimal, difflib, email, enum, fractions  # noqa
    import functools, glob, gzip, hashlib, heapq, html, http.client, http.server, inspect, ipaddress, itertools  # noqa
    import json, locale, logging, multiprocessing, pathlib, pickle, platform, random, re, shutil, statistics  # noqa
    import string, struct, tarfile, textwrap, tokenize, typing, unicodedata, unittest, urllib.request, uuid  # noqa
    import xml.etree.ElementTree, zipfile, zlib, zoneinfo  # noqa


@check
def source_lines():
    import inspect
    import json
    assert "def dumps" in inspect.getsource(json.dumps)


@check
def text_files():
    with open(path("text"), "w") as file:
        file.write("h\u00e9llo \u4f60\u597d\n" * 1000)
    with open(path("text")) as file:
        assert file.read() == "h\u00e9llo \u4f60\u597d\n" * 1000


@check
def binary_files():
    data = os.urandom(300000)
    with open(path("binary"), "wb+") as file:
        file.write(data)
        file.seek(1000)
        assert file.read(100) == data[1000:1100]
        file.truncate(5000)
    assert os.stat(path("binary")).st_size == 5000


@check
def directories():
    import shutil
    os.makedirs(path("d/e/f"))
    open(path("d/x"), "w").close()
    os.rename(path("d/x"), path("d/y"))
    assert sorted(os.listdir(path("d"))) == ["e", "y"]
    shutil.copytree(path("d"), path("copy"))
    shutil.rmtree(path("d"))
    assert not os.path.exists(path("d")) and os.path.exists(path("copy/y"))


@check
def compression():
    import gzip
    import zlib
    data = b"ObfuscationOS " * 5000
    assert zlib.decompress(zlib.compress(data)) == data and gzip.decompress(gzip.compress(data)) == data


@check
def python_recursion():
    def depth(n):
        return 1 + depth(n + 1)
    try:
        depth(0)
    except RecursionError:
        return
    raise AssertionError("no RecursionError")


@check
def native_recursion():
    import json
    try:
        json.loads("[" * 1000000)  # Small frames of a 32-bit machine take more.
    except RecursionError:
        return
    raise AssertionError("no RecursionError")


@check
def memory():
    block = bytearray(32 << 20)
    block[-1] = 1
    assert len([object() for _ in range(100000)]) == 100000


@check
def numbers():
    import math
    assert math.isclose(math.sin(1), 0.8414709848078965) and repr(0.1 + 0.2) == "0.30000000000000004"
    assert float("1e308") * 10 == math.inf and len(str(3**5000)) == 2386
    assert "%.17g" % 5e-324 == "4.9406564584124654e-324"


@check
def clocks():
    start, used = time.monotonic(), time.process_time()
    time.sleep(0.2)
    assert time.monotonic() - start >= 0.2 and used > 0 and time.thread_time() > 0
    assert time.process_time() - used < 0.2


@check
def programs():
    done = subprocess.run(["/bin/echo", "hi"], capture_output=True, text=True)
    assert done.stdout == "hi\n" and done.returncode == 0
    done = subprocess.run("cat; echo $WORD; pwd; exit 3", shell=True, input=b"in\n", capture_output=True,
                          env={"WORD": "bar"}, cwd="/")
    assert done.stdout == b"in\nbar\n/\n" and done.returncode == 3


@check
def program_timeout():
    try:
        subprocess.run(["/bin/sleep", "30"], timeout=1)
    except subprocess.TimeoutExpired:
        return
    raise AssertionError("no TimeoutExpired")


@check
def own_interpreter():
    done = subprocess.run([sys.executable, "-I", "-c", "import sys, json; print(sys.flags.isolated)"], capture_output=True)
    assert done.stdout == b"1\n" and not done.stderr, done


@check
def process_pool():
    # A file of its own: the workers import the main module again.
    with open(path("pool.py"), "w") as file:
        file.write("import multiprocessing\n"
                   "if __name__ == '__main__':\n"
                   "    with multiprocessing.Pool(2) as pool:\n"
                   "        print(multiprocessing.get_start_method(), pool.map(abs, [-1, 2, -3]))\n")
    answer = subprocess.run([sys.executable, path("pool.py")], capture_output=True, text=True, timeout=240)
    assert answer.stdout.endswith(" [1, 2, 3]\n"), answer.stderr[-300:]
    return answer.stdout.split()[0]


@check
def fork_and_wait():
    child = os.fork()
    if child == 0:
        os._exit(7)
    assert os.waitstatus_to_exitcode(os.waitpid(child, 0)[1]) == 7
    child = os.fork()
    if child == 0:
        os._exit(9)
    assert os.waitid(os.P_PID, child, os.WEXITED).si_status == 9


@check
def threads():
    from concurrent.futures import ThreadPoolExecutor
    total, lock = [], threading.Lock()

    def add():
        for _ in range(200):
            with lock:
                total.append(1)
    group = [threading.Thread(target=add) for _ in range(4)]
    for thread in group:
        thread.start()
    for thread in group:
        thread.join()
    assert len(total) == 800
    with ThreadPoolExecutor(4) as pool:
        assert sum(pool.map(lambda x: x * x, range(100))) == 328350


@check
def signals():
    hit = []
    signal.signal(signal.SIGUSR1, lambda number, frame: hit.append(number))
    os.kill(os.getpid(), signal.SIGUSR1)
    time.sleep(0.1)
    assert hit == [signal.SIGUSR1]


@check
def signal_ends_sleep():
    class Alarm(Exception):
        pass

    def ring(number, frame):
        raise Alarm
    signal.signal(signal.SIGALRM, ring)
    signal.setitimer(signal.ITIMER_REAL, 0.3)
    try:
        time.sleep(20)
    except Alarm:
        return
    raise AssertionError("slept on")


@check
def mapped_files():
    import mmap
    with open(path("map"), "wb+") as file:
        file.write(b"x" * 8192)
        file.flush()
        with mmap.mmap(file.fileno(), 0) as shared:
            shared[0] = 65
            shared.flush()
        with mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_COPY) as private:
            private[1] = 66
        file.seek(0)
        assert file.read(2) == b"Ax"


@check
def local_sockets():
    a, b = socket.socketpair()
    a.sendall(b"hi")
    assert b.recv(5) == b"hi"
    a.shutdown(socket.SHUT_WR)
    assert b.recv(5) == b""
    with socket.socket(socket.AF_UNIX) as server:
        server.bind(path("socket"))
        server.listen()

        def client():
            with socket.socket(socket.AF_UNIX) as peer:
                peer.connect(path("socket"))
                peer.sendall(b"ping")
        thread = threading.Thread(target=client)
        thread.start()
        peer, _ = server.accept()
        assert peer.recv(9) == b"ping"
        thread.join()
        peer.close()


@check
def passed_descriptors():
    a, b = socket.socketpair()
    threading.Timer(0.1, lambda: socket.send_fds(a, [b"file"], [a.fileno()])).start()
    data, descriptors, _, _ = socket.recv_fds(b, 9, 1)  # Waits for the message.
    os.write(descriptors[0], b"through")
    assert data == b"file" and b.recv(9) == b"through"
    os.close(descriptors[0])


@check
def readiness():
    import select
    a, b = socket.socketpair()
    assert select.select([b], [], [], 0) == ([], [], [])
    a.send(b"x")
    assert select.select([b], [], [], 1)[0] == [b]
    poll, epoll = select.poll(), select.epoll()
    poll.register(b, select.POLLIN)
    epoll.register(b, select.EPOLLIN)
    assert poll.poll(100) and epoll.poll(1) == [(b.fileno(), select.EPOLLIN)]


@check
def tcp():
    with socket.create_server(("127.0.0.1", 0)) as server:
        client = socket.create_connection(server.getsockname(), timeout=5)
        peer, address = server.accept()
        client.sendall(b"abc")
        assert peer.recv(9) == b"abc" and address[0] == "127.0.0.1"
        client.close()
        assert peer.recv(9) == b""
        peer.close()


@check
def udp():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as endpoint:
        endpoint.bind(("127.0.0.1", 0))
        endpoint.settimeout(2)
        endpoint.sendto(b"x", endpoint.getsockname())
        assert endpoint.recv(9) == b"x"
        endpoint.sendmsg([b"ab", b"cde"], [], 0, endpoint.getsockname())
        data, control, flags, address = endpoint.recvmsg(4)
        assert (data, control, flags) == (b"abcd", [], socket.MSG_TRUNC) and address == endpoint.getsockname()


@check
def web():
    import http.server
    import urllib.request

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            self.send_response(200)
            self.end_headers()
            self.wfile.write(self.path.encode() * 1000)

        def log_message(self, *args):
            pass
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    with urllib.request.urlopen(f"http://127.0.0.1:{server.server_port}/hello", timeout=10) as answer:
        assert answer.read() == b"/hello" * 1000
    server.shutdown()
    server.server_close()


@check
def event_loop():
    import asyncio

    async def main():
        values = await asyncio.gather(*(asyncio.sleep(0.05, i) for i in range(5)))
        child = await asyncio.create_subprocess_exec("/bin/echo", "async", stdout=asyncio.subprocess.PIPE)
        return values, (await child.communicate())[0]
    assert asyncio.run(main()) == ([0, 1, 2, 3, 4], b"async\n")


@check
def terminals():
    import pty
    master, slave = pty.openpty()
    os.write(slave, b"t\n")
    assert os.read(master, 9) == b"t\r\n" and os.isatty(slave)


@check
def file_locks():
    import fcntl
    with open(path("lock"), "w") as file:
        fcntl.flock(file, fcntl.LOCK_EX)
        fcntl.lockf(file, fcntl.LOCK_EX)


@check
def groups():
    before = os.getgroups()
    os.setgroups([7, 70000])
    assert os.getgroups() == [7, 70000]
    os.setgroups(before)
    os.sched_yield()


@check
def links():
    with open(path("name"), "w") as file:
        file.write("x")
    os.symlink("name", path("symbolic"))
    os.link(path("symbolic"), path("kept"), follow_symlinks=False)
    os.link(path("symbolic"), path("followed"), follow_symlinks=True)
    assert os.path.islink(path("kept")) and os.stat(path("name")).st_nlink == 2


@check
def copies():
    from pathlib import Path
    data = bytes(range(256)) * 600
    Path(path("whole")).write_bytes(data)
    Path(path("whole")).copy(path("copied"))
    assert Path(path("copied")).read_bytes() == data
    with open(path("whole"), "rb") as source, open(path("part"), "wb") as target:
        assert os.sendfile(target.fileno(), source.fileno(), 256, 1000) == 1000
        assert os.copy_file_range(source.fileno(), target.fileno(), 24) == 24
    assert Path(path("part")).read_bytes() == data[256:1256] + data[:24]
    try:
        open(path("missing/"), "wb")
    except IsADirectoryError:
        return
    raise AssertionError("a file with a trailing slash")


@check
def named_socket():
    from multiprocessing.connection import Client, Listener
    import stat
    with Listener(path("listener"), "AF_UNIX", authkey=b"key") as listener:
        status = os.stat(path("listener"))
        assert stat.S_ISSOCK(status.st_mode) and status.st_blocks == 0
        peer = threading.Thread(target=lambda: Client(path("listener"), authkey=b"key").send([1, "two"]))
        peer.start()
        with listener.accept() as connection:
            assert connection.recv() == [1, "two"]
        peer.join()


@check
def accounts():
    import pwd
    assert pwd.getpwuid(0).pw_name == "root"


@check
def limits():
    import resource
    assert resource.getrlimit(resource.RLIMIT_NOFILE)[0] > 0 and os.cpu_count() >= 1
    resource.getrusage(resource.RUSAGE_SELF)


@check
def descriptor_kinds():
    import select
    import stat
    left, right = socket.socketpair()
    with left, right, socket.socket() as stream, socket.socket(type=socket.SOCK_DGRAM) as datagram:
        sockets = [os.fstat(one.fileno()) for one in (left, right, stream, datagram)]
        assert all(stat.S_ISSOCK(one.st_mode) for one in sockets)
        assert len({one.st_ino for one in sockets}) == 4
        copy = os.dup(left.fileno())
        assert os.path.sameopenfile(copy, left.fileno())
        os.close(copy)
    with select.epoll() as poll:
        assert stat.S_IFMT(os.fstat(poll.fileno()).st_mode) == 0
    for made in (os.eventfd(0), os.timerfd_create(time.CLOCK_MONOTONIC)):
        assert stat.S_IFMT(os.fstat(made).st_mode) == 0
        os.close(made)


@check
def many_files():
    import select
    reader, writer = os.pipe()
    copies = [os.dup(reader) for _ in range(900)]
    try:
        poll = select.poll()
        for copy in copies:
            poll.register(copy, select.POLLIN)
        os.write(writer, b"x")
        assert len(poll.poll(0)) == 900
    finally:
        for one in (*copies, reader, writer):
            os.close(one)


@check
def many_mappings():
    import mmap
    # Neighbours differ in their protection, so that they stay apart.
    maps = [mmap.mmap(-1, mmap.PAGESIZE, flags=mmap.MAP_PRIVATE | mmap.MAP_ANONYMOUS,
                      prot=mmap.PROT_READ | (mmap.PROT_WRITE if index % 2 else 0)) for index in range(600)]
    for one in maps[1::2]:
        one[0] = 7
    assert all(one[0] == index % 2 * 7 for index, one in enumerate(maps))
    for one in maps:
        one.close()


@check
def memory_files():
    import mmap
    import shutil
    # /tmp can be part of the disk, /dev/shm is always memory.
    with tempfile.TemporaryDirectory(dir="/dev/shm") as folder:
        name = os.path.join(folder, "large")
        block = bytes(range(256)) * 256
        with open(name, "w+b") as file:
            for _ in range(16):
                file.write(block)
            file.seek(3 << 20)
            file.write(b"end")
            file.flush()
            assert os.fstat(file.fileno()).st_size == (3 << 20) + 3
            with mmap.mmap(file.fileno(), 0) as view:
                assert view[15 << 16:1 << 20] == block and view[2 << 20] == 0 and view[-3:] == b"end"
                view[2 << 20] = 9
            file.seek(2 << 20)
            assert file.read(1) == b"\x09"
        assert abs(os.stat(name).st_mtime - time.time()) < 300
        os.unlink(name)
        names = [f"n{index}" for index in range(700)]
        for one in names:
            with open(os.path.join(folder, one), "w") as file:
                file.write(one)
        assert sorted(os.listdir(folder)) == sorted(names)
        for one in names[::50]:
            with open(os.path.join(folder, one)) as file:
                assert file.read() == one
        for one in names:
            os.unlink(os.path.join(folder, one))
        # A program and its text are read from memory files as well.
        program = shutil.copy(os.path.realpath("/bin/sh"), os.path.join(folder, "busybox"))
        assert subprocess.run([program, "echo", "here"], stdout=subprocess.PIPE, check=True).stdout == b"here\n"


@check
def thread_names():
    import _thread
    seen = []
    worker = threading.Thread(target=lambda: seen.append(_thread._get_name()), name="painter-of-long-names")
    worker.start()
    worker.join()
    assert seen == ["painter-of-long"], seen


@check
def encodings():
    import locale
    assert sys.getfilesystemencoding() == "utf-8" and locale.getpreferredencoding().lower() == "utf-8"


print(f"CHECKS passed={results['ok']} failed={results['FAIL']}", flush=True)
sys.exit(results["FAIL"] != 0)
