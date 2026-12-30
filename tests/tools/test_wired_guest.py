"""Packet and admission checks for the wired runner, without a guest."""
import importlib.util
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch


def load_gate():
    root = Path(__file__).resolve().parents[2]
    with patch.object(sys, 'path', list(sys.path)), patch.dict(sys.modules):
        sys.path.insert(0, str(root / "scripts"))
        sys.path.insert(0, str(root / "tools"))
        for name in ("test_net_services", "test_net_probe"):
            sys.modules.pop(name, None)
        spec = importlib.util.spec_from_file_location("wired_gate", root / "scripts/test_wired_net.py")
        gate = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(gate)
        return gate


class WiredGuest(unittest.TestCase):
    def test_partial_probe_and_listener_close(self):
        g = load_gate()
        prefix = g.PROMPT + b"OK_NET_PROBE result="
        self.assertIsNone(g.probe_result(prefix + b"pass"))
        self.assertTrue(g.probe_result(prefix + b"pass\r\n"))
        self.assertFalse(g.probe_result(prefix + b"passive\n"))
        peer = g.Incoming()
        def response(seq, ack, flags):
            return struct.pack("!HHIIBBHHH", 9090, 42100, seq, ack, 80, flags, 2048, 0, 0)
        peer.answer(response(500, 1001, 18))
        with self.assertRaises(ValueError):
            peer.answer(response(501, 1001, 17))
        peer.answer(response(501, 1129, 24) + g.CHALLENGE)
        for _ in range(2):
            packet, = peer.answer(response(629, 1130, 17))
            body = g.checked(packet)[3]
            self.assertEqual(struct.unpack("!II", body[4:12]), (1130, 630))
            self.assertEqual(body[13], 16)
            self.assertTrue(peer.finished)

    def test_devices(self):
        g = load_gate()
        for arch in g.PROFILES:
            for model in g.IDS:
                args = g.devices(arch, model, 17, 18)
                self.assertIn("socket,id=net0,fd=17", args)
                self.assertIn("socket,id=control,fd=18", args)
                self.assertIn(model + ",id=wire", " ".join(args))
                self.assertEqual("virtio-net" in " ".join(args), model == "rtl8139")

    def test_checksums_and_echo(self):
        g = load_gate()
        self.assertEqual(g.checksum(g.checked(g.ping(2))[3]), 0)
        peer = g.Incoming()
        syn = peer.segment(2)
        self.assertEqual(g.checked(syn)[3][13], 2)
        for index in (24, 50):
            corrupt = bytearray(syn)
            corrupt[index] ^= 1
            with self.assertRaises(ValueError):
                g.checked(bytes(corrupt))
        header = lambda seq, ack, flags: struct.pack("!HHIIBBHHH", 9090, 42100, seq, ack, 80, flags, 2048, 0, 0)
        ack, data = peer.answer(header(400, 1001, 18))
        self.assertEqual(g.checked(ack)[3][13], 16)
        self.assertEqual(g.checked(data)[3][20:], g.CHALLENGE)
        with self.assertRaises(ValueError):
            peer.answer(header(401, 1129, 4))
        partial, = peer.answer(header(401, 1129, 24) + g.CHALLENGE[:8])
        self.assertEqual(g.checked(partial)[3][13], 16)
        fin, = peer.answer(header(409, 1129, 24) + g.CHALLENGE[8:])
        self.assertEqual(g.checked(fin)[3][13], 17)
        self.assertEqual(peer.received, g.CHALLENGE)
