#!/usr/bin/env python3
"""Drive the debug net-services DHCP fixture on one PCI NIC. rtl8139 is a negative control."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import select
import shutil
import socket
import struct
import subprocess
import tempfile
import time

from test_net_services import PROMPT, PROFILES, ServicesPeer, command_for, steps
from test_net_probe import network_args
from net_probe_peer import GATEWAY4, GATEWAY_MAC, checksum, ethernet, ipv4, transport_checksum4, transport_checksum6
from net_services_peer import LEASE4

IDS = {"e1000": (0x8086, 0x100e), "e1000e": (0x8086, 0x10d3),
       "igb": (0x8086, 0x10c9), "rtl8139": (0x10ec, 0x8139)}
MAC = bytes.fromhex("021122334455")
CHALLENGE = bytes(range(128))


def probe_result(serial):
    for line in serial.split(b"\n")[:-1]:
        if b"OK_NET_PROBE " in line:
            return b"result=pass" in line.split()
    return None


def devices(arch, model, fd, monitor):
    args = ["-chardev", f"socket,id=control,fd={monitor}", "-mon", "chardev=control,mode=control"]
    if model == "rtl8139":
        return args + network_args(arch, fd) + ["-device", "rtl8139,id=wire"]
    return args + ["-nic", "none", "-netdev", f"socket,id=net0,fd={fd}", "-device",
                   f"{model},id=wire,netdev=net0,mac=02:11:22:33:44:55"]


def ping(number):
    body = struct.pack("!BBHHH", 8, 0, 0, 0xa414, number) + CHALLENGE
    body = body[:2] + struct.pack("!H", checksum(body)) + body[4:]
    return ethernet(MAC, 0x800, ipv4(GATEWAY4, LEASE4, 1, body, number))


def checked(frame):
    """Verify TCP in either direction before forwarding. Ignore Ethernet padding."""
    kind, packet = frame[12:14], frame[14:]
    if kind == b"\x08\x00":
        header = (packet[0] & 15) * 4
        total = int.from_bytes(packet[2:4], "big")
        if not 20 <= header <= total <= len(packet) or checksum(packet[:header]):
            raise ValueError("bad IPv4 length or checksum")
        protocol, src, dst = packet[9], packet[12:16], packet[16:20]
        body, verify = packet[header:total], transport_checksum4
    elif kind == b"\x86\xdd":
        protocol, src, dst = packet[6], packet[8:24], packet[24:40]
        end = 40 + int.from_bytes(packet[4:6], "big")
        if end > len(packet):
            raise ValueError("truncated IPv6 payload")
        body, verify = packet[40:end], transport_checksum6
    else:
        return None
    if protocol == 6 and (len(body) < 20 or not 20 <= (body[12] >> 4) * 4 <= len(body)
                          or verify(src, dst, 6, body)):
        raise ValueError("bad TCP length or checksum")
    return protocol, src, dst, body


class Incoming:
    """One host-initiated connection. The fixture echoes a checked 128-byte challenge."""
    def __init__(self):
        self.ack = 0
        self.received = bytearray()
        self.sent = False
        self.finished = False

    def segment(self, flags, data=b""):
        seq = 1000 if flags == 2 else 1001 + (len(CHALLENGE) if self.sent else 0) + int(self.finished)
        segment = struct.pack("!HHIIBBHHH", 42100, 9090, seq, self.ack, 80, flags, 8192, 0, 0) + data
        value = transport_checksum4(GATEWAY4, LEASE4, 6, segment)
        segment = segment[:16] + struct.pack("!H", value) + segment[18:]
        return ethernet(MAC, 0x800, ipv4(GATEWAY4, LEASE4, 6, segment, seq))

    def answer(self, body):
        seq, ack = struct.unpack("!II", body[4:12])
        flags = body[13]
        if flags & 4:
            raise ValueError("guest refused TCP listener connection")
        if flags & 2:
            if not flags & 16 or ack != 1001:
                raise ValueError("invalid SYN-ACK")
            self.ack = (seq + 1) & 0xffffffff
            self.sent = False
            replies = [self.segment(16), self.segment(24, CHALLENGE)]
            self.sent = True
            return replies
        data = body[(body[12] >> 4) * 4:]
        if flags & 1:
            if (self.received != CHALLENGE or data or not flags & 16 or ack != 1002 + len(CHALLENGE)
                    or (seq + int(self.finished)) & 0xffffffff != self.ack):
                raise ValueError("unexpected guest FIN")
            self.ack = (seq + 1) & 0xffffffff
            self.finished = True
            return [self.segment(16)]
        if not data:
            return []
        if seq != self.ack or ack != 1001 + len(CHALLENGE):
            raise ValueError("unexpected echo sequence")
        self.received += data
        if not CHALLENGE.startswith(self.received):
            raise ValueError("incoming TCP echo differs")
        self.ack = (self.ack + len(data)) & 0xffffffff
        return [self.segment(17 if self.received == CHALLENGE else 16)]


class Guest:
    def __init__(self, process, net, monitor):
        self.process, self.net = process, net
        self.serial, self.frames = bytearray(), bytearray()
        self.peer = ServicesPeer()
        self.echo = Incoming()
        self.pongs = set()
        self.tcp = [0, 0]
        monitor.settimeout(10)
        self.qmp = monitor.makefile("rwb", buffering=0)
        if "QMP" not in json.loads(self.qmp.readline()):
            raise ValueError("no QMP greeting")
        self.command("qmp_capabilities")

    def command(self, command, **args):
        self.qmp.write(json.dumps({"execute": command, "arguments": args}).encode() + b"\n")
        for _ in range(64):
            reply = json.loads(self.qmp.readline())
            if "error" in reply:
                raise ValueError(reply["error"])
            if "return" in reply:
                return reply["return"]
        raise ValueError("QMP event flood")

    def send(self, frame):
        parsed = checked(frame)
        if parsed and parsed[0] == 6:
            self.tcp[0] += 1
        self.net.sendall(struct.pack("!I", len(frame)) + frame)

    def receive(self, frame):
        parsed = checked(frame)
        if parsed:
            protocol, src, dst, body = parsed
            if protocol == 6:
                self.tcp[1] += 1
                if (src, dst) == (LEASE4, GATEWAY4) and body[:4] == struct.pack("!HH", 9090, 42100):
                    for reply in self.echo.answer(body):
                        self.send(reply)
                    return
            if (protocol == 1 and (src, dst) == (LEASE4, GATEWAY4) and frame[:12] == GATEWAY_MAC + MAC
                    and body[:2] == b"\0\0" and body[4:6] == b"\xa4\x14" and body[8:] == CHALLENGE
                    and not checksum(body)):
                self.pongs.add(int.from_bytes(body[6:8], "big"))
                return
        for reply in self.peer.receive(frame, time.monotonic()):
            self.send(reply)

    def wait(self, condition, label, timeout=120):
        end = time.monotonic() + timeout
        while not condition():
            if time.monotonic() >= end:
                raise TimeoutError(label)
            ready, _, _ = select.select([self.process.stdout, self.net], [], [], 0.02)
            if self.process.stdout in ready:
                block = os.read(self.process.stdout.fileno(), 65536)
                if not block:
                    raise ValueError("QEMU exited")
                self.serial += block
                if any(marker in self.serial for marker in (b"OK_TEST_FAIL", b"boot=failed", b"state=failed",
                                                            b"cycle=fail", b"code_sync=fail", b"OK_WIRED reset=")):
                    raise ValueError("guest reported a failure or unexpected reset")
            if self.net in ready:
                data = self.net.recv(65536)
                if not data:
                    raise ValueError("network backend closed")
                self.frames += data
                while len(self.frames) >= 4:
                    length = int.from_bytes(self.frames[:4], "big")
                    if not 14 <= length <= 1514:
                        raise ValueError("invalid Ethernet frame length")
                    if len(self.frames) < length + 4:
                        break
                    self.receive(bytes(self.frames[4:4+length]))
                    del self.frames[:4+length]
            for reply in self.peer.tick(time.monotonic()):
                self.send(reply)

    def type(self, text):
        start = len(self.serial)
        self.process.stdin.write(text.encode() + b"\n")
        self.process.stdin.flush()
        return start

    def shell(self, step):
        start = self.type(step["command"])
        self.wait(lambda: PROMPT in self.serial[start:], step["name"], step["timeout"])
        error = step["check"](self.serial[start:].decode(errors="replace").replace("\r", ""), time.monotonic())
        if error:
            raise ValueError(error)

    def test(self, model):
        devices = [d for bus in self.command("query-pci") for d in bus["devices"] if d.get("qdev_id") == "wire"]
        if len(devices) != 1 or (devices[0]["id"]["vendor"], devices[0]["id"]["device"]) != IDS[model]:
            raise ValueError("requested PCI identity missing")
        self.wait(lambda: PROMPT in self.serial and probe_result(self.serial) is not None, "boot")
        if not probe_result(self.serial):
            raise ValueError("link probe failed")
        if model == "rtl8139":
            if b"name=rtl8168 " in self.serial or b"name=virtio-net state=loaded" not in self.serial:
                raise ValueError("8139 misclassified or fallback missing")
            return
        if (f"OK_DRIVER_MODULE name={model} state=loaded".encode() not in self.serial
                or b"OK_WIRED unload=pass reload=pass" not in self.serial or b"name=virtio-net " in self.serial):
            raise ValueError("missing selected module or debug reload")
        plan = {step["name"]: step for step in steps(self.peer.payload_sha256, 10, "dhcp")}
        self.shell(plan["netd"])
        if not self.peer.dhcp.stats["dhcp_ack"]:
            raise ValueError("no DHCP ACK")
        self.send(ping(1))
        self.wait(lambda: 1 in self.pongs, "ping")
        self.shell(plan["fetch-ipv4"])
        start = len(self.serial)
        self.command("set_link", name="wire", up=False)
        self.wait(lambda: b"OK_WIRED link=down" in self.serial[start:], "link down", 30)
        self.send(ping(2))
        until = time.monotonic() + 1
        self.wait(lambda: time.monotonic() >= until, "unplugged", 5)
        if 2 in self.pongs:
            raise ValueError("echo while unplugged")
        start = len(self.serial)
        self.command("set_link", name="wire", up=True)
        self.wait(lambda: b"OK_WIRED link=up" in self.serial[start:], "link up", 30)
        self.send(ping(3))
        self.wait(lambda: 3 in self.pongs, "ping after reconnect")
        start = self.type("/bin/wired-echo")
        self.wait(lambda: b"WIRED_ECHO ready" in self.serial[start:], "listen")
        self.send(self.echo.segment(2))
        self.wait(lambda: PROMPT in self.serial[start:] and self.echo.finished, "incoming TCP")
        if b"WIRED_ECHO pass" not in self.serial[start:] or not all(self.tcp):
            raise ValueError("incomplete incoming transfer")
        self.shell(plan["fetch-ipv6"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", choices=PROFILES, required=True)
    parser.add_argument("--model", choices=IDS, required=True)
    for name in ("qemu", "kernel", "rootfs", "package", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    manifest = json.loads((args.package / "manifest.json").read_text())
    expected = "rtl8168" if args.model == "rtl8139" else args.model
    if (manifest.get("architecture") != args.arch or manifest.get("mode") != "debug" or manifest.get("services")
            or not manifest.get("wired_echo") or not (args.package / "root/lib/modules" / (expected + ".okmod")).is_file()):
        parser.error("requires the unsupervised debug wired DHCP fixture and selected module")
    args.output.mkdir(parents=True, exist_ok=False)
    with tempfile.TemporaryDirectory(dir=os.environ["TMPDIR"]) as tmp:
        kernel, disk = Path(tmp) / args.kernel.name, Path(tmp) / args.rootfs.name
        shutil.copyfile(args.kernel, kernel)
        shutil.copyfile(args.rootfs, disk)
        host, backend = socket.socketpair()
        control, monitor = socket.socketpair()
        host.settimeout(10)
        argv = command_for(args.qemu, args.arch, kernel, disk, "none", native_profile=args.arch == "ppc")
        argv += devices(args.arch, args.model, backend.fileno(), monitor.fileno())
        with host, control, subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT, pass_fds=(backend.fileno(), monitor.fileno())) as proc:
            backend.close()
            monitor.close()
            guest = None
            try:
                guest = Guest(proc, host, control)
                guest.test(args.model)
            finally:
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                if guest:
                    guest.qmp.close()
                    (args.output / "serial.log").write_bytes(guest.serial)
    print(f"{args.arch} {args.model} pass", "negative control only" if args.model == "rtl8139"
          else f"DHCP, ping, link flap, TCP both directions, reload, checked TCP segments={guest.tcp}")


if __name__ == "__main__":
    main()
