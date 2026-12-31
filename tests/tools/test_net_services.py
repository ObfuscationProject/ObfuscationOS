"""Hosted tests of the WT2.3 network services (scope=model: no guest, no NIC).

- lib/netproto unit tests (tests/net/netproto_tests.c) with ASan and UBSan;
- interoperability of the C client codecs with the scripted peer's servers
  (tools/net_services_peer.py) through tests/net/netproto_cli.c: a complete
  DHCP exchange on a simulated clock, DNS A/AAAA/CNAME/NXDOMAIN, SNTP offsets
  and HTTP Content-Length and chunked bodies;
- the peer's TCP sender against a lossy, reordering model receiver;
- admission of a net-services build (tools/build_net_services.py);
- the `ip` change command parser (tests/net/netcfg_tests.c, apps/net/netcfg_parse.c);
- the peer's DHCP modes (no server, a short lease, renewal accounting) and the
  gate's netd checks (DHCP, static fallback, renewal).

Guest execution is scripts/test_net_services.py (docs/qualification/NET_SERVICES.md).
"""
import hashlib
import json
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build_net_services  # noqa: E402
import net_services_peer as peer  # noqa: E402
import importlib.util  # noqa: E402


def load_gate():
    """scripts/test_net_services.py under its own name (it shares this
    module's). Its sys.path additions and the scripts it imports are undone,
    so they never shadow tests of the same name during discovery."""
    saved_path, saved_modules = list(sys.path), set(sys.modules)
    try:
        spec = importlib.util.spec_from_file_location("net_services_gate", ROOT / "scripts/test_net_services.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        return module
    finally:
        sys.path[:] = saved_path
        for name in set(sys.modules) - saved_modules:
            origin = getattr(sys.modules[name], "__file__", None) or ""
            if origin.startswith(str(ROOT / "scripts")):
                del sys.modules[name]

SOURCES = sorted(str(p) for p in (ROOT / "lib/netproto/src").glob("*.c"))
FLAGS = ["-std=c11", "-D_GNU_SOURCE", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wconversion",
         "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer",
         "-I" + str(ROOT / "lib/netproto/include")]
MAC = "02:11:22:33:44:55"


@unittest.skipUnless(shutil.which("cc"), "host C compiler required")
class NetprotoHosted(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="netproto-")
        out = Path(cls.temp.name)
        cls.tests = out / "netproto_tests"
        cls.cli = out / "netproto_cli"
        for target, main in ((cls.tests, "tests/net/netproto_tests.c"), (cls.cli, "tests/net/netproto_cli.c")):
            subprocess.run(["cc", *FLAGS, *SOURCES, str(ROOT / main), "-o", str(target)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_cli(self, *args, data: bytes | None = None) -> str:
        result = subprocess.run([str(self.cli), *map(str, args)], input=data, capture_output=True, check=True)
        return result.stdout.decode().strip()

    def test_family_fallback_and_dumps(self):
        binary = Path(self.temp.name) / "net6"
        subprocess.run(["cc", *FLAGS, *SOURCES, str(ROOT / "tests/net/net6_tests.c"), "-o", binary], check=True)
        subprocess.run([binary], check=True, timeout=8)

    @unittest.skipUnless(os.environ.get("OK_TEST_KERNEL_SDK"), "needs an exported SDK")
    def test_network_policy(self):
        binary = Path(self.temp.name) / "policy"
        include = Path(os.environ["OK_TEST_KERNEL_SDK"]) / "include"
        subprocess.run(["c++", "-std=c++23", "-O1", "-Wall", "-Wextra", "-Werror", "-I", include, "-I", ROOT,
                        ROOT / "tests/net/network_policy_tests.cpp", "-o", binary], check=True)
        subprocess.run([binary], check=True, timeout=8)

    def test_netd_lease_changes(self):
        binary = Path(self.temp.name) / "netd-lease"
        config = Path(self.temp.name) / "no-fallback.conf"
        config.write_text("dhcp yes\nfallback none\n")
        subprocess.run(["cc", *FLAGS, *SOURCES, str(ROOT / "tests/net/netd_lease_tests.c"),
                        "-o", str(binary)], check=True)
        subprocess.run([binary, "-c", config], check=True, timeout=8)
        offline = subprocess.run([binary, "--disconnected", "-c", config], check=True, timeout=8,
                                 text=True, capture_output=True)
        self.assertEqual(offline.stderr.count("no lease and no static fallback"), 1)
        fallback = Path(self.temp.name) / "fallback.conf"
        fallback.write_text("dhcp yes\nfallback static\naddress 192.0.2.9/24\n")
        static = Path(self.temp.name) / "static.conf"
        static.write_text("dhcp no\naddress 192.0.2.9/24\n")
        for scene, chosen in (("bad-router", config), ("bad-route", config), ("host", config), ("refused", fallback),
                              ("ignored", fallback), ("static", static), ("boot", config), ("replug", config),
                              ("idle", static), ("watch", static)):
            with self.subTest(scene=scene):
                subprocess.run([binary, "--scene", scene, "-c", chosen], check=True, timeout=8, capture_output=True)

    def test_netd_controls(self):
        binary = Path(self.temp.name) / "netd-controls"
        subprocess.run(["cc", *FLAGS, *SOURCES, str(ROOT / "tests/net/netd_control_tests.c"),
                        "-o", str(binary)], check=True)
        for case in ("boot", "retry", "dhcp", "disconnected", "short", "expired", "probe", "probe-short", "offline",
                     "policy", "broken", "online", "offline-watch", "policy-watch"):
            with self.subTest(case=case):
                subprocess.run([binary, case], check=True, timeout=8)

    def test_netd_waits(self):
        binary = Path(self.temp.name) / "netd-waits"
        subprocess.run(["cc", *FLAGS, *SOURCES, "-ffunction-sections", "-Wl,--gc-sections",
                        str(ROOT / "tests/net/netd_wait_tests.c"), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True, timeout=8)

    def test_unit_suite(self):
        result = subprocess.run([str(self.tests)], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertRegex(result.stdout, r"netproto: \d+ checks, 0 failures")

    # netd ---------------------------------------------------------------------

    @unittest.skipIf(not shutil.which("unshare") or
                     subprocess.run(["unshare", "-rn", "true"], capture_output=True).returncode,
                     "needs an own network namespace")
    def test_netd_stays_without_a_network(self):
        """Exiting made PID 1 start it again every second for ever."""
        out = Path(self.temp.name)
        subprocess.run(["cc", "-D_GNU_SOURCE", "-O1", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT / "lib/netproto/include"),
                        *SOURCES, *(str(ROOT / "apps/net" / f"{name}.c") for name in ("net", "netcfg", "netcfg_parse", "netd")),
                        "-o", str(out / "netd")], check=True)
        config = out / "netd.conf"
        config.write_text("interface none0\ndhcp yes\ndhcp-attempts 1\ndhcp-timeout-ms 100\ndhcp-retry-s 1\nfallback none\n")
        command = ["unshare", "-rn", str(out / "netd"), "-c", str(config)]
        once = subprocess.run([*command, "-1"], capture_output=True, text=True, timeout=20)
        self.assertEqual(once.returncode, 1, once.stderr)
        self.assertIn("no lease and no static fallback", once.stderr)
        with self.assertRaises(subprocess.TimeoutExpired) as stayed:
            subprocess.run(command, capture_output=True, timeout=4)
        self.assertEqual(stayed.exception.stderr.count(b"no lease"), 1)

    # DHCP ---------------------------------------------------------------------

    def dhcp_session(self, attempts: int = 0):
        return subprocess.Popen([str(self.cli), "dhcp-session", MAC, "7", "1000", str(attempts)],
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)

    @staticmethod
    def read_until_wait(process) -> list[str]:
        lines = []
        while True:
            line = process.stdout.readline().strip()
            if not line:
                raise AssertionError("dhcp-session ended: " + repr(lines))
            lines.append(line)
            if line.startswith("WAIT "):
                return lines

    def test_dhcp_exchange_with_peer_server(self):
        server = peer.DhcpServer(lease_seconds=120)
        process = self.dhcp_session()
        try:
            lines = self.read_until_wait(process)
            sends = [line for line in lines if line.startswith("SEND ")]
            self.assertEqual(len(sends), 1)
            _, destination, discover = sends[0].split()
            self.assertEqual(destination, "255.255.255.255")
            # The first DISCOVER is lost: the client retransmits after its timeout.
            wait = int(lines[-1].split()[1])
            self.assertTrue(750 <= wait <= 1250, wait)
            process.stdin.write(f"TICK {wait}\n")
            lines = self.read_until_wait(process)
            discover = [line for line in lines if line.startswith("SEND ")][0].split()[2]
            mac, address, offer, chaddr = server.reply(bytes.fromhex(discover))
            self.assertEqual((mac, address), (peer.BROADCAST_MAC, peer.BROADCAST4))
            self.assertEqual(chaddr.hex(":"), MAC)
            process.stdin.write(f"RECV {offer.hex()}\n")
            lines = self.read_until_wait(process)
            request = [line for line in lines if line.startswith("SEND ")][0].split()[2]
            self.assertIn("requesting", lines[-1])
            _, _, ack, _ = server.reply(bytes.fromhex(request))
            process.stdin.write(f"RECV {ack.hex()}\n")
            lines = self.read_until_wait(process)
            bound = [line for line in lines if line.startswith("BOUND ")]
            self.assertEqual(bound, ["BOUND 192.0.2.50/24 server 192.0.2.1 router 192.0.2.1 dns 192.0.2.1 "
                                     "ntp 192.0.2.1 domain example.test lease 120 t1 60 t2 105"])
            self.assertEqual(server.stats["dhcp_offer"], 1)
            self.assertEqual(server.stats["dhcp_ack"], 1)
            # T1: a unicast renewal to the server, acknowledged by the peer.
            process.stdin.write("TICK 60000\n")
            lines = self.read_until_wait(process)
            send = [line for line in lines if line.startswith("SEND ")][0].split()
            self.assertEqual(send[1], "192.0.2.1")
            mac, address, ack, _ = server.reply(bytes.fromhex(send[2]))
            self.assertEqual(address, bytes((192, 0, 2, 50)))  # unicast to ciaddr
            process.stdin.write(f"RECV {ack.hex()}\n")
            lines = self.read_until_wait(process)
            self.assertTrue(any(line.startswith("BOUND 192.0.2.50/24") for line in lines), lines)
        finally:
            process.stdin.write("QUIT\n")
            process.stdin.close()
            process.wait(timeout=10)
            process.stdout.close()

    def test_dhcp_nak_and_exhaustion(self):
        server = peer.DhcpServer()
        process = self.dhcp_session(attempts=2)
        try:
            lines = self.read_until_wait(process)
            discover = [line for line in lines if line.startswith("SEND ")][0].split()[2]
            _, _, offer, chaddr = server.reply(bytes.fromhex(discover))
            server.leases[chaddr] = bytes((192, 0, 2, 51))  # the lease moved: the REQUEST is refused
            process.stdin.write(f"RECV {offer.hex()}\n")
            lines = self.read_until_wait(process)
            request = [line for line in lines if line.startswith("SEND ")][0].split()[2]
            _, _, nak, _ = server.reply(bytes.fromhex(request))
            self.assertEqual(server.stats["dhcp_nak"], 1)
            process.stdin.write(f"RECV {nak.hex()}\n")
            lines = self.read_until_wait(process)
            self.assertIn("NAK", lines)
            # A pause, then two unanswered DISCOVERs and FAILED.
            self.assertFalse(any(line.startswith("SEND ") for line in lines))
            seen = []
            for _ in range(6):
                wait = int(lines[-1].split()[1])
                process.stdin.write(f"TICK {max(wait, 1)}\n")
                lines = self.read_until_wait(process)
                seen += lines
                if "FAILED" in lines:
                    break
            self.assertIn("FAILED", seen)
            self.assertEqual(sum(line.startswith("SEND ") for line in seen), 2)
        finally:
            process.stdin.write("QUIT\n")
            process.stdin.close()
            process.wait(timeout=10)
            process.stdout.close()

    # DNS ----------------------------------------------------------------------

    def resolve(self, ident: int, name: str, qtype: int) -> list[str]:
        query = bytes.fromhex(self.run_cli("dns-query", ident, name, qtype))
        answer = peer.dns_answer(query)
        self.assertIsNotNone(answer)
        return self.run_cli("dns-parse", ident, name, qtype, answer.hex()).split()

    def test_dns_with_peer_server(self):
        self.assertEqual(self.resolve(0x1111, "files.example.test", 1), ["0", "300", "files.example.test", "192.0.2.100"])
        self.assertEqual(self.resolve(0x2222, "FILES.example.test.", 28),
                         ["0", "600", "files.example.test", "2001:db8:1::100"])
        self.assertEqual(self.resolve(0x3333, "www.example.test", 28),
                         ["0", "300", "files.example.test", "2001:db8:1::100"])
        self.assertEqual(self.resolve(0x4444, "missing.example.test", 1)[0], "2")  # NXDOMAIN
        # A reply to another query (ID) is a mismatch, not an answer.
        query = bytes.fromhex(self.run_cli("dns-query", 5, "files.example.test", 1))
        self.assertEqual(self.run_cli("dns-parse", 6, "files.example.test", 1, peer.dns_answer(query).hex()).split()[0],
                         "5")

    # SNTP ---------------------------------------------------------------------

    def test_sntp_with_peer_server(self):
        now = time.time()
        # The client clock is 1000.25 s behind the server.
        client = now - 1000.25
        seconds, nanoseconds = int(client), int((client % 1) * 1e9)
        request = bytes.fromhex(self.run_cli("ntp-request", seconds, nanoseconds))
        reply = peer.ntp_answer(request, now)
        # Two milliseconds later, which can be in the next second.
        arrival = divmod(nanoseconds + 2_000_000, 1_000_000_000)
        status, stratum, offset, delay = self.run_cli("ntp-parse", request.hex(), reply.hex(), seconds + arrival[0],
                                                      arrival[1]).split()
        self.assertEqual((status, stratum), ("0", "2"))
        self.assertAlmostEqual(int(offset) / 1e9, 1000.25 - 0.001, delta=0.002)
        self.assertAlmostEqual(int(delay) / 1e9, 0.002, delta=0.001)
        # A reply whose originate timestamp is not ours is refused.
        other = bytes.fromhex(self.run_cli("ntp-request", seconds + 1, 0))
        self.assertEqual(self.run_cli("ntp-parse", other.hex(), reply.hex(), seconds, 0).split()[0], "1")

    # HTTP ---------------------------------------------------------------------

    def test_http_bodies_from_peer_server(self):
        payload = peer.payload_bytes(20000)
        server = peer.HttpServer(peer.HTTP4, random.Random(1), payload)
        digest = hashlib.sha256(payload).hexdigest()
        for path, chunked in (("/payload.bin", "0"), ("/chunked.bin", "1")):
            response, _ = server.respond(f"GET {path} HTTP/1.1\r\nHost: x\r\n\r\n".encode())
            self.assertEqual(self.run_cli("http-parse", data=response).split(),
                             ["done", "200", "20000", digest, chunked])
        response, _ = server.respond(b"GET /nothing HTTP/1.1\r\n\r\n")
        self.assertEqual(self.run_cli("http-parse", data=response).split()[:3], ["done", "404", "10"])
        truncated, _ = server.respond(b"GET /payload.bin HTTP/1.1\r\n\r\n")
        self.assertNotEqual(self.run_cli("http-parse", data=truncated[:-1]).split()[0], "done")


@unittest.skipUnless(shutil.which("cc"), "host C compiler required")
class NetcfgHosted(unittest.TestCase):
    def test_netd_ipv6(self):
        with tempfile.TemporaryDirectory(prefix="netd6-") as temp:
            binary = Path(temp) / "netd6"
            subprocess.run(["cc", *FLAGS, *SOURCES, "-ffunction-sections", "-Wl,--gc-sections",
                            ROOT / "tests/net/netd6_tests.c", "-o", binary], check=True)
            subprocess.run([binary], cwd=temp, check=True, timeout=8)

    def test_policy_file(self):
        with tempfile.TemporaryDirectory(prefix="net-policy-") as temp:
            binary = Path(temp) / "net-policy"
            subprocess.run(["cc", *FLAGS, *SOURCES, "-ffunction-sections", "-Wl,--gc-sections",
                            ROOT / "tests/net/policy_file_tests.c", "-o", binary], check=True)
            subprocess.run([binary], cwd=temp, check=True, timeout=8)

    def test_sntp_family_fallback(self):
        with tempfile.TemporaryDirectory(prefix="sntp-") as temp:
            binary = Path(temp) / "sntp"
            subprocess.run(["cc", *FLAGS, *SOURCES, ROOT / "tests/net/sntp_tests.c", "-o", binary], check=True)
            result = subprocess.run([binary], check=True, timeout=8, capture_output=True, text=True)
            self.assertIn("sntp: 192.0.2.100 stratum 2", result.stdout)

    def test_dual_stack_display_and_probe(self):
        with tempfile.TemporaryDirectory(prefix="ip-") as temp:
            binary = Path(temp) / "ip"
            subprocess.run(["cc", *FLAGS, *SOURCES, ROOT / "tests/net/ip_tests.c", "-o", binary], check=True)
            subprocess.run([binary], check=True, timeout=8)

    def test_parser(self):
        with tempfile.TemporaryDirectory(prefix="netcfg-") as temp:
            binary = Path(temp) / "netcfg_tests"
            subprocess.run(["cc", *FLAGS, "-I" + str(ROOT / "apps/net"), *SOURCES, str(ROOT / "apps/net/netcfg_parse.c"),
                            str(ROOT / "tests/net/netcfg_tests.c"), "-o", str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
            self.assertRegex(result.stdout, r"netcfg: \d+ checks, 0 failures")


def dhcp_request(kind: int, chaddr: bytes, ciaddr: bytes = bytes(4), flags: int = 0x8000) -> bytes:
    head = struct.pack("!BBBB", 1, 1, 6, 0) + b"\x01\x02\x03\x04" + struct.pack("!HH", 0, flags) + ciaddr + \
        bytes(12) + chaddr + bytes(10) + bytes(192) + peer.DHCP_MAGIC
    return head + bytes((53, 1, kind, 255))


class PeerDhcpModes(unittest.TestCase):
    """The services peer's DHCP switches used by the gate's DHCP runs."""
    MAC = bytes.fromhex("021122334455")

    def test_net6_scenario(self):
        service = peer.Net6Peer()
        advert = service.router_advertisement(peer.ALL_NODES)
        self.assertEqual(advert[-24:], struct.pack("!BBHI", 25, 3, 0, 1800) + peer.GATEWAY6)
        self.assertEqual(peer.transport_checksum6(peer.GATEWAY6, peer.ALL_NODES, 58, advert[40:]), 0)
        arp = bytes(8) + self.MAC + bytes(10) + peer.LEASE4
        self.assertEqual(service.arp(arp)[0][28:32], peer.LEASE4)
        discover = dhcp_request(1, self.MAC)
        self.assertEqual(service.dhcp.reply(discover)[2][16:20], peer.LEASE4)
        decline = dhcp_request(4, self.MAC)[:-1] + bytes((50, 4)) + peer.LEASE4 + bytes((54, 4)) + peer.GATEWAY4 + b"\xff"
        self.assertIsNone(service.dhcp.reply(decline))
        candidate = service.dhcp.reply(discover)[2]
        self.assertEqual(candidate[19], 51)
        self.assertIn(121, peer.dhcp_options(candidate[240:]))
        address = candidate[16:20]
        request = dhcp_request(3, self.MAC, address, 0)
        self.assertFalse(service.udp4(address, peer.GATEWAY4, peer.udp(address, peer.GATEWAY4, 68, 67, request), 1))
        self.assertTrue(service.udp4(address, peer.BROADCAST4, peer.udp(address, peer.BROADCAST4, 68, 67, request), 2))
        service.guest_mac = self.MAC
        name = peer.dns_name("files.example.test")
        query = struct.pack("!HHHHHH", 42, 256, 1, 0, 0, 0) + name + struct.pack("!HH", 28, 1)
        replies = service.ipv6(peer.ipv6(peer.HTTP6, peer.GATEWAY6, 17,
                                         peer.udp(peer.HTTP6, peer.GATEWAY6, 4000, 53, query)))
        self.assertEqual(len(replies), 4)
        self.assertEqual(replies[-1], replies[-2])
        self.assertNotEqual(replies[1], replies[2])
        self.assertEqual(replies[-1][62:], peer.dns_answer(query))
        self.assertEqual(service.withdraw()[-20:-16], bytes(4))
        plan = load_gate().net6_steps(service)
        self.assertIsNone(plan[0]["check"]("dhcp: conflict, declined\ndhcp: lease renewed\n"
                                          "configured eth0 dhcp 192.0.2.51/24 applied", 0))
        self.assertTrue(plan[-2]["check"]("default via fe80::1\nrdnss fe80::1", 0))

        good = "has address 192.0.2.100 (dns 192.0.2.1 ttl 300)"
        self.assertIsNone(plan[-1]["check"](good, 0))
        self.assertEqual(service.ipv6(peer.ipv6(peer.HTTP6, peer.GATEWAY6, 17,
                                               peer.udp(peer.HTTP6, peer.GATEWAY6, 4000, 53, query))), [])
        self.assertTrue(plan[-1]["check"](good, 0))

    def frame(self, source: bytes, destination: bytes, payload: bytes) -> bytes:
        segment = peer.udp(source, destination, 68, 67, payload)
        return peer.ethernet(peer.BROADCAST_MAC, 0x0800, peer.ipv4(source, destination, 17, segment, 1))

    def test_no_server_and_short_lease(self):
        quiet = peer.ServicesPeer(dhcp=False)
        quiet.guest_mac = self.MAC
        packet = peer.ipv4(bytes(4), peer.BROADCAST4, 17, peer.udp(bytes(4), peer.BROADCAST4, 68, 67, dhcp_request(1, self.MAC)), 1)
        self.assertEqual(quiet.ipv4(packet, 0.0), [])
        self.assertEqual(quiet.service_stats()["dhcp_discover"], 0)
        self.assertEqual(quiet.service_stats()["udp_unhandled"], 1)
        server = peer.DhcpServer(lease_seconds=30)
        _, _, offer, _ = server.reply(dhcp_request(1, self.MAC))
        options = peer.dhcp_options(offer[240:])
        self.assertEqual(struct.unpack("!I", options[51])[0], 30)
        self.assertEqual(struct.unpack("!I", options[58])[0], 15)

    def test_unicast_renewal_is_counted(self):
        services = peer.ServicesPeer(lease_seconds=30)
        services.guest_mac = self.MAC
        services.dhcp.leases[self.MAC] = peer.LEASE4
        renewal = dhcp_request(3, self.MAC, peer.LEASE4, flags=0)
        packet = peer.ipv4(peer.LEASE4, peer.GATEWAY4, 17, peer.udp(peer.LEASE4, peer.GATEWAY4, 68, 67, renewal), 1)
        frames = services.ipv4(packet, 0.0)
        self.assertEqual(services.service_stats()["dhcp_unicast_from_lease"], 1)
        self.assertEqual(services.service_stats()["dhcp_ack"], 1)
        self.assertEqual(len(frames), 1)
        # The ACK goes back unicast to the lease (ciaddr set, no BROADCAST flag: RFC 2131 4.1).
        self.assertEqual(frames[0][30:34], peer.LEASE4)


class GateChecks(unittest.TestCase):
    """scripts/test_net_services.py's netd checks (no guest)."""
    LEASE = "netd: dhcp: bound server 192.0.2.1 lease 600\n" \
            "netd: configured eth0 dhcp 192.0.2.50/24 gateway 192.0.2.1 dns 192.0.2.1 ntp 192.0.2.1 applied\n"
    STATIC = "netd: dhcp: no-answer attempts=3\n" \
             "netd: configured eth0 static 192.0.2.2/24 gateway 192.0.2.1 dns 192.0.2.1 ntp 192.0.2.1 applied\n"

    @classmethod
    def setUpClass(cls):
        cls.gate = load_gate()

    def check(self, method, output, renew=False, step="netd"):
        plan = self.gate.steps("0" * 64, 10.0, method, renew)
        return next(entry for entry in plan if entry["name"] == step)["check"](output, 0.0)

    def test_methods(self):
        self.assertIsNone(self.check(None, self.LEASE))
        self.assertIsNone(self.check(None, self.STATIC))
        self.assertIsNone(self.check("dhcp", self.LEASE))
        self.assertIn("not dhcp", self.check("dhcp", self.STATIC))
        self.assertIsNone(self.check("static", self.STATIC))
        self.assertIn("not static", self.check("static", self.LEASE))
        moved = self.LEASE.replace("192.0.2.50/24", "192.0.2.60/24")
        self.assertIn("not the leased address", self.check("dhcp", moved))
        refused = self.LEASE.replace(" applied", " not-applied SIOCSIFADDR=EPERM kernel-address none")
        self.assertIn("address not applied", self.check("dhcp", refused))

    def test_renewal_step(self):
        self.assertEqual(len(self.gate.steps("0" * 64, 10.0, "dhcp")), 8)
        self.assertEqual(len(self.gate.steps("0" * 64, 10.0, "dhcp", True)), 9)
        self.assertIsNone(self.check("dhcp", self.LEASE + "netd: dhcp: lease renewed\n", True, "netd-renew"))
        self.assertIn("not renewed", self.check("dhcp", self.LEASE, True, "netd-renew"))


class PeerTcp(unittest.TestCase):
    """The peer's HTTP sender against a model receiver that loses and reorders."""

    def transfer(self, loss: int, reorder: int, seed: int) -> tuple[bytes, dict]:
        rng = random.Random(seed)
        payload = peer.payload_bytes(30000, seed)
        server = peer.HttpServer(peer.HTTP4, random.Random(seed), payload)
        guest = bytes((192, 0, 2, 2))
        port, now = 50000, 0.0
        isn = 1000

        def segment(flags, sequence, ack, data=b"", window=1024):
            body = struct.pack("!HHIIBBHHH", port, 80, sequence, ack, 5 << 4, flags, window, 0, 0) + data
            value = peer.transport_checksum4(guest, peer.HTTP4, 6, body)
            return body[:16] + struct.pack("!H", value) + body[18:]

        def parse(raw):
            _, _, sequence, ack, offset, flags, _ = struct.unpack("!HHIIBBH", raw[:16])
            return sequence, flags, raw[(offset >> 4) * 4:]

        inbound = server.receive(guest, segment(0x02, isn, 0), now)
        sequence, flags, _ = parse(inbound[0])
        self.assertEqual(flags, 0x12)
        rcv_nxt = sequence + 1
        request = b"GET /payload.bin HTTP/1.1\r\nHost: x\r\n\r\n"
        queue = server.receive(guest, segment(0x18, isn + 1, rcv_nxt, request), now)
        received = bytearray()
        held: list[tuple[float, bytes]] = []
        fin = False
        for _ in range(20000):
            now += 0.01
            queue += [raw for _, raw in server.tick(now)]
            due = [raw for at, raw in held if at <= now]
            held = [(at, raw) for at, raw in held if at > now]
            arriving = []
            for raw in queue:
                if rng.randrange(100) < loss:
                    continue
                if rng.randrange(100) < reorder:
                    held.append((now + 0.05, raw))
                    continue
                arriving.append(raw)
            queue = []
            for raw in due + arriving:
                sequence, flags, data = parse(raw)
                if sequence == rcv_nxt and (data or flags & 0x01):
                    received += data
                    rcv_nxt += len(data) + (1 if flags & 0x01 else 0)
                    fin = fin or bool(flags & 0x01)
                ack = segment(0x10, isn + 1 + len(request), rcv_nxt & 0xFFFFFFFF)
                if rng.randrange(100) >= loss:
                    queue += server.receive(guest, ack, now)
            if fin and not held:
                break
        return bytes(received), server.stats

    def test_lossless_and_lossy_transfers(self):
        expected = peer.payload_bytes(30000, 3)
        for loss, reorder in ((0, 0), (10, 10), (25, 20)):
            received, stats = self.transfer(loss, reorder, 3)
            self.assertTrue(received.endswith(expected), (loss, reorder, len(received)))
            self.assertTrue(received.startswith(b"HTTP/1.1 200 OK\r\n"))
            if loss:
                self.assertGreater(stats["http_timeouts"] + stats["http_fast_retransmissions"], 0)


class BuildAdmission(unittest.TestCase):
    def fake_build(self, root: Path, arch="x86_64") -> str:
        (root / "stage/bin").mkdir(parents=True)
        files = {}
        for program in build_net_services.PROGRAMS:
            target = root / "stage/bin" / program
            target.write_bytes(b"\x7fELF\x02\x01\x01\x03\x00" + program.encode())
            files[f"stage/bin/{program}"] = hashlib.sha256(target.read_bytes()).hexdigest()
        manifest = {**build_net_services.build_inputs(), "schema_version": 1, "name": "net-services", "architecture": arch, "mode": "debug",
                    "programs": list(build_net_services.PROGRAMS), "status": "built-not-executed",
                    "personality": {"elf_osabi": 3}, "files": files}
        (root / "manifest.json").write_text(json.dumps(manifest))
        return hashlib.sha256((root / "manifest.json").read_bytes()).hexdigest()

    def test_admission(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            pin = self.fake_build(root)
            self.assertEqual(build_net_services.admit(root, pin, "x86_64", "debug")["architecture"], "x86_64")
            with self.assertRaises(ValueError):
                build_net_services.admit(root, "0" * 64, "x86_64")
            with self.assertRaises(ValueError):
                build_net_services.admit(root, pin, "arm32")
            with self.assertRaises(ValueError):
                build_net_services.admit(root, pin, "x86_64", "release")
            (root / "stage/bin/fetch").write_bytes(b"\x7fELF\x02\x01\x01\x03\x00changed")
            with self.assertRaises(ValueError):
                build_net_services.admit(root, pin, "x86_64")


class DomainDevices(unittest.TestCase):
    def test_the_card_gets_a_line_of_its_own(self):
        gate = load_gate()
        from_nic = ["-device", "virtio-net-pci,netdev=net0", "-device", "virtio-rng-pci-non-transitional,rng=entropy0"]
        self.assertEqual(gate.domain_devices("x86_64", from_nic),
                         ["-device", "virtio-net-pci,netdev=net0,addr=0x8,romfile=",
                          "-device", "virtio-rng-pci-non-transitional,rng=entropy0,addr=0x5"])
        self.assertEqual(gate.domain_devices("aarch64", ["-device", "virtio-net-device"]),
                         ["-device", "virtio-net-device", "-global", "virtio-mmio.force-legacy=false"])
        for arch, nic in (("x86_64", "virtio-net-pci,netdev=net0,mac=02:11:22:33:44:55,disable-legacy=on"),
                          ("aarch64", "virtio-net-device,netdev=net0,mac=02:11:22:33:44:55")):
            self.assertEqual(gate.domain_devices(arch, ["-device", "virtio-rng-pci", "-device", nic], "e1000e"),
                             ["-device", "virtio-rng-pci", "-device",
                              "e1000e,netdev=net0,mac=02:11:22:33:44:55,romfile="])


if __name__ == "__main__":
    unittest.main()
