"""scripts/test_halt_after_udp.py: the NIC each run attaches (no guest)."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts'))
import test_halt_after_udp as halt  # noqa: E402

ARCHES = ('i386', 'x86_64', 'aarch64', 'arm32', 'rv64', 'rv32', 'loongarch64', 'mips', 'mips64', 'ppc')


class HaltAfterUdpScriptTests(unittest.TestCase):
    def test_waits_for_the_terminal_result(self):
        self.assertIsNone(halt.halt_result(b"OK_INIT_CONTROL 1 OK\n" + halt.SEAL))
        failure = b"OK_SHUTDOWN clean=0 failed=NIC transmit drain timed out"
        self.assertIsNone(halt.halt_result(failure))
        loss = b"OK_SHUTDOWN abandoned_frames=1 abandoned_stages=3\r\n"
        self.assertEqual(halt.halt_result(loss + failure + b"\r\n"), "drain-timeout")
        for incomplete in (b"", loss.replace(b"=1", b"=0"), loss.replace(b"=3", b"=0")):
            self.assertEqual(halt.halt_result(incomplete + failure + b"\n"), "shutdown-failed")
        self.assertEqual(halt.halt_result(b"OK_SHUTDOWN clean=0 failed=reset failed\n"), "shutdown-failed")
        self.assertEqual(halt.halt_result(b"OK_INIT_CONTROL 1 ERROR code=unsupported\n"), "refused-unsupported")
        self.assertEqual(halt.halt_result(halt.SEAL + b"\n" + halt.CLEAN), "clean-halt")

    def test_explicit_nic_requires_completed_workload(self):
        self.assertTrue(halt.probe_ok("none", "none", None))
        for nic in ("virtio", "stalled"):
            self.assertFalse(halt.probe_ok(nic, "none", None))
            self.assertFalse(halt.probe_ok(nic, "send-close", None))
        for workload, sent in (("send-close", 4), ("open-close", 0)):
            def probe(result):
                return halt.PROBE.search(f"OK_NATIVE_UDP mode={workload} socket={result}\r\n".encode())
            for nic in ("virtio", "stalled"):
                self.assertTrue(halt.probe_ok(nic, workload, probe(f"pass sent={sent} close=0")))
                for result in ("-19", "pass", "pass sent=-11 close=0", "pass sent=1 close=0",
                               f"pass sent={sent} close=-5", f"pass sent={4 - sent} close=0"):
                    self.assertFalse(halt.probe_ok(nic, workload, probe(result)))
            self.assertTrue(halt.probe_ok("none", workload, probe("-19")))

    def test_default_keeps_the_gate_command(self):
        for arch in ARCHES:
            self.assertEqual(halt.nic_args(arch, 'default'), [])

    def test_none_disables_default_nics(self):
        for arch in ARCHES:
            self.assertEqual(halt.nic_args(arch, 'none'), ['-nic', 'none'])

    def test_virtio_matches_the_distribution_transport(self):
        for arch in ARCHES:
            for nic, netdev in (('virtio', 'socket,id=n0,fd=7'), ('stalled', 'hubport,id=n0,hubid=0')):
                argv = halt.nic_args(arch, nic, 7)
                self.assertEqual(argv[:4], ['-nic', 'none', '-netdev', netdev])
            device = argv[5]
            if arch in ('aarch64', 'arm32', 'rv64', 'rv32'):
                self.assertTrue(device.startswith('virtio-net-device,netdev=n0,'), device)
                self.assertNotIn('disable-legacy', device)
            else:
                self.assertTrue(device.startswith('virtio-net-pci,netdev=n0,'), device)
                self.assertTrue(device.endswith(',disable-legacy=on'), device)


if __name__ == '__main__':
    unittest.main()
