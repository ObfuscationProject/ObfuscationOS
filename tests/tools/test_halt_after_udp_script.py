"""scripts/test_halt_after_udp.py: the NIC each run attaches (no guest)."""
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'scripts'))
import test_halt_after_udp as halt  # noqa: E402
import static_udp_peer as peer  # noqa: E402

ARCHES = ('i386', 'x86_64', 'aarch64', 'arm32', 'rv64', 'rv32', 'loongarch64', 'mips', 'mips64', 'ppc')


class HaltAfterUdpScriptTests(unittest.TestCase):
    def run_harness(self, nic, tail, *, workload='send-close', frames=(), expect='clean',
                    recovery=False, fsck=0):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            kernel, disk, out = root / 'kernel.bin', root / 'disk', root / 'out'
            kernel.touch()
            disk.touch()
            argv = ['test_halt_after_udp', '--arch', 'x86_64', '--kernel', str(kernel),
                    '--rootfs', str(disk), '--out', str(out), '--qemu', 'unused',
                    '--nic', nic, '--workload', workload, '--expect', expect, '--timeout', '1']
            reader, writer = os.pipe()
            with os.fdopen(reader, 'rb') as serial, os.fdopen(writer, 'wb', buffering=0) as guest:
                guest.write(b'OK_STORAGE scope=hardware source=virtio filesystem=ext4 mode=rw '
                            b'journal=ordered writer=durable\n' + halt.PROMPT)
                process = mock.Mock(stdout=serial)
                process.wait.side_effect = guest.close
                commands = []
                packets = []

                def respond(command):
                    commands.append(command)
                    if command == b'service-ctl halt\n':
                        guest.write(tail)
                        guest.close()
                    else:
                        packets.extend(frames)
                        sent = 4 if workload == 'send-close' else 0
                        guest.write(f'OK_NATIVE_UDP mode={workload} socket=pass sent={sent} close=0\n'.encode()
                                    + halt.PROMPT)

                sink = mock.Mock()
                sink.fileno.return_value = reader
                sink.recv.side_effect = lambda *args: packets.pop(0) if packets else b''
                peer_fd = mock.Mock()
                peer_fd.fileno.return_value = 7
                process.stdin.write.side_effect = respond
                tools = [mock.Mock(stdout='needs_recovery' if recovery else '', returncode=0),
                         mock.Mock(returncode=fsck)]
                with mock.patch.object(sys, 'argv', argv), mock.patch.object(sys, 'stdout', io.StringIO()), \
                        mock.patch.object(halt.socket, 'socketpair', return_value=(sink, peer_fd)), \
                        mock.patch.object(halt.subprocess, 'Popen', return_value=process), \
                        mock.patch.object(halt.subprocess, 'run', side_effect=tools):
                    code = halt.main()
            expected = [] if workload == 'none' else [f'udp-probe {workload}\n'.encode()]
            self.assertEqual(commands, expected + [b'service-ctl halt\n'])
            result = json.loads((out / 'result.json').read_text())
            self.assertEqual(code, int(result['status'] != 'pass'))
            return result

    def test_waits_for_the_terminal_result(self):
        self.assertIsNone(halt.halt_result(b"OK_INIT_CONTROL 1 OK\n" + halt.SEAL))
        failure = b"OK_SHUTDOWN clean=0 failed=Virtio net reset timed out"
        self.assertIsNone(halt.halt_result(failure))
        loss = b"OK_SHUTDOWN abandoned_frames=1 abandoned_stages=3\r\n"
        self.assertEqual(halt.halt_result(loss + failure + b"\r\n"), "shutdown-failed")
        self.assertEqual(halt.halt_result(b"OK_INIT_CONTROL 1 ERROR code=unsupported\n"), "refused-unsupported")
        self.assertEqual(halt.halt_result(halt.SEAL + b"\n" + halt.CLEAN + b"\n"), "clean-halt")

    def test_stalled_requires_abandonment_and_clean_storage(self):
        loss = b'OK_SHUTDOWN abandoned_frames=2 abandoned_stages=0\r\n'
        seal, clean = halt.SEAL + b'\n', halt.CLEAN + b'\r\n'
        good = seal + loss + clean
        for workload in ('open-close', 'send-close'):
            result = self.run_harness('stalled', good, workload=workload)
            self.assertEqual((result['status'], result['sealed'], result['abandoned_frames'],
                              result['abandoned_stages']), ('pass', True, 2, 0))
        for bad in (loss + seal + clean, good.replace(b'durable', b'durable-failed'),
                    seal + clean, loss + good, good.replace(b'=2', b'=0'), good.replace(b'stages=0', b'stages=3'),
                    loss + clean, seal + loss, seal + clean + loss, good.replace(b'action=halt', b'action=reboot'),
                    loss + b'OK_SHUTDOWN clean=0 failed=Virtio net TX is not idle\n'):
            with self.subTest(tail=bad):
                self.assertEqual(self.run_harness('stalled', bad)['status'], 'fail')
        for fault in ({'recovery': True}, {'fsck': 4}):
            self.assertEqual(self.run_harness('stalled', good, **fault)['status'], 'fail')

    def test_nic_fault_requires_failed_shutdown_without_seal(self):
        loss = b'OK_SHUTDOWN abandoned_frames=1 abandoned_stages=3\n'
        failure = loss + b'OK_SHUTDOWN clean=0 failed=Virtio net reset timed out\n'
        self.assertEqual(self.run_harness('stalled', failure)['status'], 'fail')
        self.assertEqual(self.run_harness('stalled', failure, expect='nic-fault')['status'], 'pass')
        corrupt = failure.replace(b'reset timed out', b'TX used length is not zero')
        self.assertEqual(self.run_harness('stalled', corrupt, expect='nic-fault')['status'], 'pass')
        for bad in (halt.SEAL + b'\n' + failure, failure.replace(b'reset timed out', b'TX is not idle'),
                    failure.replace(b'stages=3', b'stages=0'), failure + halt.CLEAN + b'\n'):
            self.assertEqual(self.run_harness('stalled', bad, expect='nic-fault')['status'], 'fail')

    def test_host_sink_requires_the_probe_datagram(self):
        clean = halt.SEAL + b'\n' + halt.CLEAN + b'\n'

        def packet(port=12345, data=b'HALT', source=49153):
            return peer.datagram(peer.LOCAL_MAC, peer.PEER_MAC, peer.LOCAL_IP, peer.PEER_IP,
                                 source, port, 0x9001, data)

        good = packet()
        self.assertEqual(self.run_harness('virtio', clean)['status'], 'fail')
        result = self.run_harness('virtio', clean, frames=(peer.arp_request(), good, peer.arp_reply()))
        self.assertEqual(result['status'], 'pass')
        self.assertTrue(result['frame_received'])
        self.assertEqual(self.run_harness('virtio', clean, frames=(good,))['status'], 'pass')
        for frames in ((peer.arp_reply(),), (packet(12346),), (packet(data=b'HALT!'),),
                       (packet(data=b'FAIL'),), (packet(source=0),), (good[:45],), (peer.request(2),)):
            self.assertEqual(self.run_harness('virtio', clean, frames=frames)['status'], 'fail')
        for offset in (0, 6, 12, 16, 20, 23, 24, 26, 30, 38, 40, 42):
            bad = bytearray(good)
            bad[offset] ^= 1
            self.assertFalse(halt.probe_frame(bad))
        self.assertEqual(self.run_harness('virtio', clean, workload='open-close')['status'], 'pass')

    def test_no_workload_skips_the_probe_but_requires_a_clean_seal(self):
        clean = halt.CLEAN + b'\n'
        for nic in ('virtio', 'stalled', 'default', 'none'):
            with self.subTest(nic=nic):
                baseline = self.run_harness(nic, halt.SEAL + b'\n' + clean, workload='none')
                self.assertEqual(baseline['status'], 'pass')
                self.assertNotIn('socket', baseline)
                self.assertEqual(self.run_harness(nic, clean, workload='none')['status'], 'fail')

    def test_explicit_nic_requires_completed_workload(self):
        for nic in ("virtio", "stalled"):
            self.assertFalse(halt.probe_ok(nic, "open-close", None))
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
