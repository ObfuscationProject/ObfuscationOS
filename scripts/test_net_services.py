#!/usr/bin/env python3
"""Run the WT2.3 network-services gate: the net-services fixture image
(xmake net-services-fixture-image) against the scripted services peer
(tools/net_services_peer.py) on a QEMU socket netdev.

After the kernel link probe passes, the harness types each step at the rescue
shell and checks its output before the next one:

  netd -1            interface configuration (DHCP, or the static fallback)
  ip addr / ip route the kernel's addresses and netd's routes
  resolve NAME       DNS A and AAAA through netd's name server
  sntp               the clock is stepped to the peer's (host) time
  fetch -s SHA URL   HTTP over TCP by name, payload SHA-256 verified
                     (Content-Length over IPv4, chunked through a CNAME,
                     and over IPv6)

`--loss N` drops N percent of service packets in each direction and
`--reorder N` holds back N percent of the peer's service frames so later ones
overtake them. `--require-dhcp` fails the run unless netd bound a lease and
the kernel runs it (use the DHCP fixture, which boots unconfigured);
`--renew` then shortens the lease to 30 s and adds a ninth step, `netd -n 1`,
which must renew it at T1 (a unicast REQUEST from the leased address).
`--no-dhcp-server` leaves DHCP unanswered and requires netd's static
fallback. `--supervised` runs a fixture built with
`--net_services_supervised` (config/services-net.conf): PID1 starts netd as a
service before the console, so the first step checks netd's service status
and the configuration it reported at boot instead of running `netd -1`, and
three more steps restart netd through PID1 and check that the new instance
configured the interface again. This is QEMU device execution against a scripted peer, not
physical hardware.

Use --net6 on the unsupervised DHCP fixture for the conflict, rebinding,
classless route, IPv6 DNS, TCP and RDNSS withdrawal checks.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import select
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "scripts"))
from net_services_peer import Net6Peer, ServicesPeer  # noqa: E402
from qemu_distro import command_for  # noqa: E402
from test_net_probe import PROFILES, network_args  # noqa: E402

PROMPT = b"oksh> "


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def supervised(plan: list[dict], serial: bytearray, method: str | None) -> list[dict]:
    """Swap `netd -1` for the PID1-supervised netd's status and boot report,
    and append a restart through PID1 that must configure the link again."""
    netd_check = plan[0]["check"]

    def configured_lines() -> list[str]:
        text = serial.decode(errors="replace").replace("\r", "")
        return re.findall(r"netd: configured eth0 [^\n]*", text)

    def status(generation: int):
        def check(out: str, typed_at: float) -> str | None:
            if not re.search(rf"SERVICE service=netd pid=\d+ generation={generation} phase=ready mode=simple", out):
                return f"netd is not a ready simple service at generation {generation}"
            lines = configured_lines()
            if len(lines) < generation:
                return f"{len(lines)} netd configuration reports, expected {generation}"
            return netd_check(lines[generation - 1], typed_at)
        return check

    def restarted(out: str, _: float) -> str | None:
        # PID1 acknowledges the generation it retires; the status step sees the new one.
        return None if re.search(r"ACCEPTED service=netd pid=\d+ generation=1", out) else "PID1 did not restart netd"

    def boot_status(out: str, typed_at: float) -> str | None:
        text = serial.decode(errors="replace")
        if not re.search(r"NATIVE_PID1 [^\r\n]*event=launch service=netd\b", text):
            return "PID1 did not launch netd"
        return status(1)(out, typed_at)

    def wait_configured(out: str, typed_at: float) -> str | None:
        return status(2)(out, typed_at)

    return ([{"name": "netd-supervised", "command": "service-ctl status netd", "check": boot_status, "timeout": 60}]
            + plan[1:] +
            [{"name": "netd-restart", "command": "service-ctl restart netd", "check": restarted, "timeout": 60},
             # netd reports after its DHCP exchange: the runner waits before typing.
             {"name": "netd-reconfigured", "command": "service-ctl status netd", "check": wait_configured,
              "timeout": 60, "delay": 8},
             {"name": "ip-addr-after-restart", "command": "/bin/ip addr", "check": plan[1]["check"], "timeout": 60}])


def steps(sha: str, clock_tolerance: float, method: str | None, renew: bool = False) -> list[dict]:
    """Each step: the command line and the checks on its output. `method`
    ("dhcp" or "static") is the configuration netd must have applied."""
    def netd(out: str, _: float) -> str | None:
        configured = re.search(r"netd: configured eth0 (\w+) (\S+) gateway (\S+) dns (\S+) ntp (\S+) (applied|not-applied.*)", out)
        if not configured:
            return "no configuration line"
        if configured.group(6) != "applied":
            return "address not applied: " + configured.group(6)
        if method and configured.group(1) != method:
            return f"configured by {configured.group(1)}, not {method}: " + \
                (re.search(r"netd: dhcp: (.*)", out) or [None, "?"])[1]
        if method == "dhcp" and configured.group(2) != "192.0.2.50/24":
            return "not the leased address: " + configured.group(2)
        return None

    def netd_renew(out: str, _: float) -> str | None:
        if not re.search(r"netd: configured eth0 dhcp 192\.0\.2\.50/24 .* applied", out):
            return "the lease was not applied"
        if "netd: dhcp: lease renewed" not in out:
            return "the lease was not renewed"
        return None

    def ip_addr(out: str, _: float) -> str | None:
        if not re.search(r"inet 192\.0\.2\.\d+/24 brd 192\.0\.2\.255 scope global eth0", out):
            return "no IPv4 address"
        if "inet6 2001:db8:1:0:11:22ff:fe33:4455/64 scope global" not in out:
            return "no autoconfigured IPv6 address"
        if "inet6 fe80::11:22ff:fe33:4455/64 scope link" not in out or "link/ether 02:11:22:33:44:55" not in out:
            return "no link-local address or hardware address"
        return None

    def ip_route(out: str, _: float) -> str | None:
        if "default via 192.0.2.1 dev eth0" not in out or "192.0.2.0/24 dev eth0 proto kernel scope link" not in out:
            return "IPv4 routes missing"
        return None

    def resolve(out: str, _: float) -> str | None:
        if not re.search(r"files\.example\.test has address 192\.0\.2\.100 \(dns 192\.0\.2\.1 ttl 300\)", out):
            return "no A answer from DNS"
        if not re.search(r"files\.example\.test has IPv6 address 2001:db8:1::100 \(dns 192\.0\.2\.1 ttl \d+\)", out):
            return "no AAAA answer from DNS"
        if "localhost has address 127.0.0.1 (hosts)" not in out:
            return "hosts file not consulted first"
        if "missing.example.test: not found (NXDOMAIN from 192.0.2.1)" not in out:
            return "NXDOMAIN not reported"
        return None

    def sntp(out: str, typed_at: float) -> str | None:
        stepped = re.search(r"sntp: clock set to (\d+) ", out)
        if not re.search(r"sntp: 192\.0\.2\.1 stratum 2 offset [-+]\d+\.\d{3} ms delay [-+]\d+\.\d{3} ms", out):
            return "no SNTP measurement"
        if not stepped:
            return "clock not set"
        skew = int(stepped.group(1)) - time.time()
        if abs(skew) > clock_tolerance:
            return f"guest clock {stepped.group(1)} differs from host time by {skew:.1f} s"
        return None

    def fetch(expected_address: str, chunked: bool):
        def check(out: str, _: float) -> str | None:
            if f"fetch: connected to {expected_address} port 80 (dns)" not in out:
                return "did not connect by name"
            if not re.search(r"fetch: HTTP 200 OK, 49152 bytes" + (r" \(chunked\)" if chunked else "") + r" in \d+ ms", out):
                return "wrong HTTP status, size or coding"
            if f"fetch: sha256 {sha} verified" not in out:
                return "payload checksum not verified"
            return None
        return check

    return [
        {"name": "netd", "command": "/bin/netd -1", "check": netd, "timeout": 120},
        {"name": "ip-addr", "command": "/bin/ip addr", "check": ip_addr, "timeout": 60},
        {"name": "ip-route", "command": "/bin/ip route", "check": ip_route, "timeout": 60},
        {"name": "resolve", "command": "/bin/resolve files.example.test localhost missing.example.test",
         "check": resolve, "timeout": 120},
        {"name": "sntp", "command": "/bin/sntp", "check": sntp, "timeout": 120},
        {"name": "fetch-ipv4", "command": f"/bin/fetch -4 -s {sha} http://files.example.test/payload.bin",
         "check": fetch("192.0.2.100", False), "timeout": 300},
        {"name": "fetch-chunked-cname", "command": f"/bin/fetch -4 -s {sha} http://www.example.test/chunked.bin",
         "check": fetch("192.0.2.100", True), "timeout": 300},
        {"name": "fetch-ipv6", "command": f"/bin/fetch -6 -s {sha} http://files.example.test/payload.bin",
         "check": fetch("2001:db8:1::100", False), "timeout": 300},
    ] + ([{"name": "netd-renew", "command": "/bin/netd -n 1", "check": netd_renew, "timeout": 120}] if renew else [])


def net6_steps(peer):
    def step(name, command, *expected, absent="", delay=0):
        def check(out, _):
            for item in expected:
                if item not in out:
                    return "missing " + item
            if absent and absent in out:
                return "unexpected " + absent
            if name == "conflict-rebind":
                stats = peer.service_stats()
                for key in ("conflicts", "declines", "renewal_lost", "rebind"):
                    if not stats.get(key):
                        return "peer missed " + key
            if name == "dns6" and peer.stats["dns6"] < 2:
                return "missing IPv6 questions"
            if name == "dns4" and peer.stats["dns6_after_withdraw"]:
                return "queried a withdrawn server"
            return None
        return dict(name=name, command=command, check=check, timeout=150, delay=delay)

    return [
        step("conflict-rebind", "/bin/netd -n 1", "dhcp: conflict, declined", "dhcp: lease renewed",
             "configured eth0 dhcp 192.0.2.51/24", " applied", absent="configured eth0 dhcp 192.0.2.50"),
        step("addresses", "/bin/ip addr", "inet 192.0.2.51/24", "inet6 2001:db8:1:", "inet6 fe80:"),
        step("routes", "/bin/ip route", "default via fe80:", "rdnss fe80:", "198.51.100.0/24 via 192.0.2.1"),
        step("dns6", "/bin/resolve files.example.test", "has IPv6 address 2001:db8:1::100 (dns fe80:",
             "has address 192.0.2.100 (dns fe80:"),
        step("probe6", "/bin/ip -6 probe 2001:db8:1::100 80", "TCP connected to 2001:db8:1::100"),
        step("withdraw", "/bin/ip -6 route", "default via fe80:", absent="rdnss ", delay=2),
        step("dns4", "/bin/resolve files.example.test", "has address 192.0.2.100 (dns 192.0.2.1"),
    ]


def domain_devices(arch: str, command: list[str], driver: str = "virtio_net") -> list[str]:
    """The NIC that the Linux driver is for, where the kernel's driver domain looks for it."""
    if driver != "virtio_net":
        # A PCI card may sit in any slot and share its line.
        return [re.sub(r"^virtio-net-(pci|device)(.*?)(,disable-legacy=on)?$", rf"{driver}\2,romfile=", word)
                for word in command]
    # A virtio NIC has a fixed place and there an interrupt line of its own.
    if arch == "aarch64":
        return [*command, "-global", "virtio-mmio.force-legacy=false"]
    places = {"virtio-net-pci": ",addr=0x8,romfile=", "virtio-rng-pci": ",addr=0x5"}
    return [word + next((place for name, place in places.items() if word.startswith(name)), "") for word in command]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--arch", choices=PROFILES, required=True)
    parser.add_argument("--qemu", type=Path, required=True)
    parser.add_argument("--kernel", type=Path, required=True, help="fixtures/net-services/distro/kernel.bin")
    parser.add_argument("--package", type=Path, required=True, help="fixtures/net-services/package")
    parser.add_argument("--rootfs", type=Path, required=True, help="the build's SimpleFS image")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--loss", type=int, default=0, help="percent of service packets dropped each way")
    parser.add_argument("--reorder", type=int, default=0, help="percent of peer service frames held back")
    parser.add_argument("--clock-tolerance", type=float, default=10.0)
    dhcp = parser.add_mutually_exclusive_group()
    dhcp.add_argument("--require-dhcp", action="store_true", help="netd must apply a DHCP lease")
    dhcp.add_argument("--no-dhcp-server", action="store_true", help="DHCP unanswered; netd must apply its static fallback")
    parser.add_argument("--net6", action="store_true", help="DHCP fixture, unsupervised, conflict and IPv6 peer")
    parser.add_argument("--renew", action="store_true", help="with --require-dhcp: a 30 s lease, renewed by netd -n 1")
    parser.add_argument("--supervised", action="store_true",
                        help="the fixture's PID1 supervises netd (xmake f --net_services_supervised=y)")
    parser.add_argument("--linux-driver", nargs="?", const="virtio_net", choices=("virtio_net", "e1000e"),
                        help="the image carries this Linux driver: the kernel's driver domain must own the link")
    parser.add_argument("--timeout", type=float, default=900.0)
    args = parser.parse_args()
    if args.linux_driver and args.arch not in ("x86_64", "aarch64"):
        raise SystemExit("the driver domain exists on x86_64 and aarch64")
    manifest_path = args.package / "manifest.json"
    for path in (args.qemu, args.kernel, args.rootfs, manifest_path):
        if not path.is_file():
            raise SystemExit(f"missing input: {path}")
    manifest = json.loads(manifest_path.read_text())
    if manifest.get("fixture") != "net-services" or manifest.get("architecture") != args.arch:
        raise SystemExit("the package is not this profile's net-services fixture")
    if bool(manifest.get("services") == "netd") != args.supervised:
        raise SystemExit("--supervised must match the fixture's services manifest")
    args.output.mkdir(parents=True, exist_ok=False)
    if args.renew and not args.require_dhcp:
        raise SystemExit("--renew needs --require-dhcp")
    peer = ServicesPeer(seed=0x4E5356, loss_percent=args.loss, reorder_percent=args.reorder,
                        dhcp=not args.no_dhcp_server, lease_seconds=30 if args.renew else 600)
    method = "dhcp" if args.require_dhcp else "static" if args.no_dhcp_server else None
    plan = steps(peer.payload_sha256, args.clock_tolerance, method, args.renew)
    if args.net6:
        if args.supervised or args.renew or args.no_dhcp_server or args.loss or args.reorder:
            raise SystemExit("--net6 uses its own unsupervised DHCP scenario and packet faults")
        peer = Net6Peer()
        method = "dhcp"
        plan = net6_steps(peer)
    serial = bytearray()
    if args.supervised:
        if args.renew:
            raise SystemExit("--renew runs netd -n 1 by hand; it does not combine with --supervised")
        plan = supervised(plan, serial, method)
    inputs = {"qemu": digest(args.qemu), "kernel": digest(args.kernel), "rootfs": digest(args.rootfs),
              "package_manifest": digest(manifest_path), "runner": digest(Path(__file__)),
              "peer": digest(ROOT / "tools/net_services_peer.py"), "probe_peer": digest(ROOT / "tools/net_probe_peer.py")}
    markers: list[str] = []
    results: list[dict] = []
    verdict = "timeout"
    probe_passed = False
    current = None  # (index, typed_at, serial offset)
    host, backend = socket.socketpair()
    with tempfile.TemporaryDirectory(prefix="obfuscationos-netservices-") as temp:
        # Private copies: QEMU locks its drives (the x86 kernel is a disk image).
        rootfs = Path(temp) / args.rootfs.name
        shutil.copy2(args.rootfs, rootfs)
        kernel = Path(temp) / args.kernel.name
        shutil.copy2(args.kernel, kernel)
        # Native userland on PPC runs only on the e500v2 single-CPU profile.
        command = command_for(args.qemu.resolve(), args.arch, kernel, rootfs, "none",
                              native_profile=args.arch == "ppc")
        command += network_args(args.arch, backend.fileno())
        if args.linux_driver:
            command = domain_devices(args.arch, command, args.linux_driver)
        process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                   pass_fds=(backend.fileno(),))
        backend.close()
        assert process.stdout is not None and process.stdin is not None
        frames, pending = bytearray(), b""
        deadline = time.monotonic() + args.timeout
        step_deadline = None
        next_step = 0
        last_done = 0.0
        ready = False
        try:
            while time.monotonic() < deadline and verdict == "timeout":
                readable, _, _ = select.select([process.stdout, host], [], [], 0.02)
                now = time.monotonic()
                if process.stdout in readable:
                    chunk = os.read(process.stdout.fileno(), 65536)
                    if not chunk:
                        verdict = "qemu-exited"
                        break
                    serial += chunk
                    pending += chunk
                    while b"\n" in pending:
                        raw, pending = pending.split(b"\n", 1)
                        line = raw.decode(errors="replace").rstrip("\r")
                        at = line.find("OK_NET_")
                        if at >= 0:
                            line = line[at:]
                            markers.append(line)
                            print(line, flush=True)
                            if line.startswith("OK_NET_PROBE "):
                                probe_passed = " result=pass " in line + " "
                                if not probe_passed:
                                    verdict = "probe-failed"
                        if line.startswith("OK_TEST_FAIL ") or "boot=failed" in line:
                            verdict = "boot-failed"
                    if current is not None and serial.find(PROMPT, current[2]) >= 0:
                        index, typed_at, offset = current
                        end = serial.find(PROMPT, offset)
                        out = serial[offset:end].decode(errors="replace").replace("\r", "")
                        problem = plan[index]["check"](out, typed_at)
                        results.append({"step": plan[index]["name"], "command": plan[index]["command"],
                                        "seconds": round(now - typed_at, 3), "output": out,
                                        "status": "fail" if problem else "pass", "problem": problem})
                        print(f"[net-services] {plan[index]['name']}: {'FAIL ' + problem if problem else 'pass'} "
                              f"({now - typed_at:.1f} s)", flush=True)
                        current = None
                        ready = True
                        last_done = now
                        if args.net6 and plan[index]["name"] == "probe6":
                            frame = peer.withdraw()
                            host.sendall(struct.pack("!I", len(frame)) + frame)
                        if problem:
                            verdict = "fail"
                # The first command waits for the shell prompt once the
                # probe passed (a marker may follow an unterminated prompt).
                if not ready and probe_passed and next_step == 0 and PROMPT in serial[-4096:]:
                    ready = True
                if (verdict == "timeout" and current is None and ready and next_step < len(plan) and
                        now < last_done + plan[next_step].get("delay", 0)):
                    pass  # the step waits; serial and the peer keep being served
                elif verdict == "timeout" and current is None and ready:
                    ready = False
                    if next_step == len(plan):
                        verdict = "pass"
                    else:
                        text = plan[next_step]["command"]
                        process.stdin.write(f"{text}\n".encode())
                        process.stdin.flush()
                        current = (next_step, now, len(serial))
                        step_deadline = now + plan[next_step]["timeout"]
                        next_step += 1
                if current is not None and step_deadline is not None and now > step_deadline:
                    index, typed_at, offset = current
                    results.append({"step": plan[index]["name"], "command": plan[index]["command"],
                                    "status": "timeout", "output": serial[offset:].decode(errors="replace")})
                    verdict = "step-timeout"
                if host in readable:
                    data = host.recv(65536)
                    if not data:
                        verdict = "netdev-closed"
                        break
                    frames += data
                    while len(frames) >= 4:
                        length = struct.unpack("!I", frames[:4])[0]
                        if len(frames) < 4 + length:
                            break
                        frame = bytes(frames[4:4 + length])
                        del frames[:4 + length]
                        for reply in peer.receive(frame, now):
                            host.sendall(struct.pack("!I", len(reply)) + reply)
                for reply in peer.tick(now):
                    host.sendall(struct.pack("!I", len(reply)) + reply)
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
            host.close()
    (args.output / "serial.log").write_bytes(bytes(serial))
    if verdict == "pass" and args.linux_driver and b"OK_LIBLINUX net=attached" not in serial:
        verdict = "domain-absent"
    netd_line = next((line for r in results if r["step"] in ("netd", "conflict-rebind") for line in r["output"].splitlines()
                      if line.startswith("netd: dhcp: ")), None)
    result = {"schema": 1, "scope": "qemu-device-execution", "architecture": args.arch, "verdict": verdict,
              "loss_percent": args.loss, "reorder_percent": args.reorder, "payload_sha256": peer.payload_sha256,
              "required_method": method, "net6": args.net6, "renew": args.renew, "supervised": args.supervised,
              "linux_driver": args.linux_driver,
              "dhcp": netd_line, "steps": results, "markers": markers, "peer": peer.service_stats(),
              "fixture": manifest, "command": command, "inputs": inputs,
              "serial_sha256": digest(args.output / "serial.log")}
    (args.output / "result.json").write_text(json.dumps(result, indent=2, sort_keys=True) + "\n")
    passed = sum(r["status"] == "pass" for r in results)
    print(f"[net-services] arch={args.arch} verdict={verdict} steps={passed}/{len(plan)} loss={args.loss} "
          f"reorder={args.reorder}")
    return 0 if verdict == "pass" else 1


if __name__ == "__main__":
    raise SystemExit(main())
