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
        failure = b"OK_SHUTDOWN failed=NIC transmit drain timed out"
        self.assertIsNone(halt.halt_result(failure))
        self.assertEqual(halt.halt_result(failure + b"\r\n"), "drain-timeout")
        self.assertEqual(halt.halt_result(b"OK_SHUTDOWN failed=reset failed\n"), "shutdown-failed")
        self.assertEqual(halt.halt_result(b"OK_INIT_CONTROL 1 ERROR code=unsupported\n"), "refused-unsupported")
        self.assertEqual(halt.halt_result(halt.SEAL + b"\n" + halt.CLEAN), "clean-halt")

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
