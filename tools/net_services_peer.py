"""Scripted network services for the WT2.3 network-services gate
(scripts/test_net_services.py).

`ServicesPeer` extends the link-probe peer (tools/net_probe_peer.py: ARP,
ICMP echo, router and neighbour advertisements, the TCP echo the kernel link
probe uses) with the services a client network needs:

- DHCPv4 server on 192.0.2.1:67 (RFC 2131): DISCOVER/OFFER, REQUEST/ACK|NAK,
  INFORM/ACK and RELEASE, leasing 192.0.2.50 with mask, router, DNS, domain
  and NTP options;
- DNS server on 192.0.2.1:53 (RFC 1035): files.example.test A/AAAA, the
  www.example.test CNAME, NXDOMAIN for other names, compressed answers;
- SNTP server on 192.0.2.1:123 (RFC 4330), stratum 2, serving host time;
- HTTP/1.1 server on 192.0.2.100:80 and [2001:db8:1::100]:80 over its own
  TCP (retransmission timer with backoff, fast retransmit, slow start, zero
  window probes), serving a deterministic payload by Content-Length
  (/payload.bin) or chunked coding (/chunked.bin).

Faults apply to service traffic only (UDP to these ports and TCP port 80), so
the kernel link probe runs as before: `loss_percent` drops packets in both
directions and `reorder_percent` holds peer-to-guest frames back 20-80 ms so
that later frames overtake them. Every frame is built and checked here,
independently of the guest's codecs.
"""
from __future__ import annotations

import hashlib
import ipaddress
import random
import struct
import time

from net_probe_peer import (ALL_NODES, ECHO4, GATEWAY4, GATEWAY6, GATEWAY_MAC, Peer, checksum, ethernet, icmp6,
                            ipv4, ipv6, transport_checksum4, transport_checksum6)

BROADCAST_MAC = b"\xff" * 6
BROADCAST4 = b"\xff" * 4
HTTP4 = ECHO4
HTTP6 = ipaddress.IPv6Address("2001:db8:1::100").packed
LEASE4 = ipaddress.IPv4Address("192.0.2.50").packed
DOMAIN = "example.test"
ZONE_A = {"files.example.test": [HTTP4]}
ZONE_AAAA = {"files.example.test": [HTTP6]}
ZONE_CNAME = {"www.example.test": "files.example.test"}
DHCP_MAGIC = bytes((99, 130, 83, 99))
NTP_UNIX_OFFSET = 2208988800
HTTP_PORT = 80


def udp_checksum(source: bytes, destination: bytes, segment: bytes) -> int:
    value = (transport_checksum6(source, destination, 17, segment) if len(source) == 16
             else transport_checksum4(source, destination, 17, segment))
    return value or 0xFFFF


def udp(source: bytes, destination: bytes, sport: int, dport: int, payload: bytes) -> bytes:
    body = struct.pack("!HHHH", sport, dport, 8 + len(payload), 0) + payload
    return body[:6] + struct.pack("!H", udp_checksum(source, destination, body)) + body[8:]


def payload_bytes(size: int, seed: int = 0x5EED) -> bytes:
    """Deterministic, incompressible-looking payload (SHA-256 counter stream)."""
    out = bytearray()
    counter = 0
    while len(out) < size:
        out += hashlib.sha256(struct.pack("!QQ", seed, counter)).digest()
        counter += 1
    return bytes(out[:size])


# ---- DNS ------------------------------------------------------------------------

def dns_name(name: str) -> bytes:
    out = b""
    for label in name.split("."):
        out += bytes((len(label),)) + label.encode()
    return out + b"\0"


def read_dns_name(message: bytes, at: int) -> tuple[str, int]:
    labels, end, jumps = [], None, 0
    while True:
        length = message[at]
        if length & 0xC0 == 0xC0:
            if end is None:
                end = at + 2
            at = (length & 0x3F) << 8 | message[at + 1]
            jumps += 1
            if jumps > 16:
                raise ValueError("compression loop")
            continue
        if length == 0:
            return ".".join(labels).lower(), end if end is not None else at + 1
        labels.append(message[at + 1:at + 1 + length].decode("ascii", "replace"))
        at += 1 + length


def dns_answer(query: bytes) -> bytes | None:
    """The server's reply to one query, or None for packets it ignores."""
    if len(query) < 12:
        return None
    ident, flags, qdcount = struct.unpack("!HHH", query[:6])
    if flags & 0x8000 or (flags >> 11) & 0xF or qdcount != 1:
        return None
    try:
        name, end = read_dns_name(query, 12)
    except (IndexError, ValueError):
        return None
    qtype, qclass = struct.unpack("!HH", query[end:end + 4])
    question = query[12:end + 4]
    answers, rcode = [], 0
    owner = 0xC00C
    current = name
    if current in ZONE_CNAME and qtype != 5:
        target = ZONE_CNAME[current]
        rdata = dns_name(target)
        answers.append((owner, 5, 300, rdata))
        # The target name follows in the answer: point at its rdata (offset
        # computed when the message is assembled).
        current = target
        owner = None
    records = (ZONE_A if qtype == 1 else ZONE_AAAA if qtype == 28 else {}).get(current, [])
    for record in records:
        answers.append((owner, qtype, 300 if qtype == 1 else 600, record))
    known = current in ZONE_A or current in ZONE_AAAA or name in ZONE_CNAME
    if not known:
        rcode = 3
    header = struct.pack("!HHHHHH", ident, 0x8180 | (flags & 0x0100) | rcode, 1, len(answers), 0, 0)
    message = bytearray(header + question)
    cname_rdata_at = None
    for record_owner, rtype, ttl, rdata in answers:
        if record_owner is None:
            record_owner = 0xC000 | cname_rdata_at
        message += struct.pack("!HHHIH", record_owner, rtype, 1, ttl, len(rdata))
        if rtype == 5:
            cname_rdata_at = len(message)
        message += rdata
    return bytes(message)


# ---- DHCP -----------------------------------------------------------------------

def dhcp_options(raw: bytes) -> dict[int, bytes]:
    options, at = {}, 0
    while at < len(raw):
        code = raw[at]
        if code == 0:
            at += 1
            continue
        if code == 255:
            break
        length = raw[at + 1]
        options[code] = options.get(code, b"") + raw[at + 2:at + 2 + length]
        at += 2 + length
    return options


class DhcpServer:
    def __init__(self, lease_seconds: int = 600, classless: bool = False) -> None:
        self.classless = classless
        self.lease_seconds = lease_seconds
        self.leases: dict[bytes, bytes] = {}
        self.stats = {"dhcp_discover": 0, "dhcp_request": 0, "dhcp_inform": 0, "dhcp_release": 0,
                      "dhcp_offer": 0, "dhcp_ack": 0, "dhcp_nak": 0}

    def reply(self, request: bytes) -> tuple[bytes, bytes, bytes, bytes] | None:
        """(destination MAC, destination IP, payload, client hardware address) or None."""
        if len(request) < 240 or request[0] != 1 or request[1:3] != b"\x01\x06" or request[236:240] != DHCP_MAGIC:
            return None
        xid, flags = request[4:8], struct.unpack("!H", request[10:12])[0]
        ciaddr, chaddr = request[12:16], request[28:34]
        options = dhcp_options(request[240:])
        kind = options.get(53, b"\0")[0]
        if kind == 1:
            self.stats["dhcp_discover"] += 1
            self.leases.setdefault(chaddr, LEASE4)
            return self.build(2, xid, flags, b"\0" * 4, self.leases[chaddr], chaddr, ciaddr)
        if kind == 3:
            self.stats["dhcp_request"] += 1
            wanted = options.get(50) or ciaddr
            server = options.get(54)
            if server is not None and server != GATEWAY4:
                return None  # the client selected another server
            if self.leases.get(chaddr) == wanted:
                return self.build(5, xid, flags, ciaddr, wanted, chaddr, ciaddr)
            return self.build(6, xid, flags, ciaddr, b"\0" * 4, chaddr, ciaddr)
        if kind == 4 and self.classless and options.get(54) == GATEWAY4 and options.get(50) == LEASE4:
            self.stats["declines"] = self.stats.get("declines", 0) + 1
            self.leases[chaddr] = LEASE4[:3] + bytes((51,))
            return None
        if kind == 8:
            self.stats["dhcp_inform"] += 1
            return self.build(5, xid, flags, ciaddr, b"\0" * 4, chaddr, ciaddr, inform=True)
        if kind == 7:
            self.stats["dhcp_release"] += 1
            self.leases.pop(chaddr, None)
        return None

    def build(self, kind: int, xid: bytes, flags: int, ciaddr: bytes, yiaddr: bytes, chaddr: bytes,
              client_ip: bytes, inform: bool = False):
        self.stats["dhcp_" + {2: "offer", 5: "ack", 6: "nak"}[kind]] += 1
        head = struct.pack("!BBBB", 2, 1, 6, 0) + xid + struct.pack("!HH", 0, flags) + ciaddr + yiaddr + \
            GATEWAY4 + b"\0" * 4 + chaddr + b"\0" * 10 + b"\0" * 192 + DHCP_MAGIC
        options = bytes((53, 1, kind, 54, 4)) + GATEWAY4
        if kind != 6:
            if not inform:
                options += struct.pack("!BBI", 51, 4, self.lease_seconds)
                options += struct.pack("!BBI", 58, 4, self.lease_seconds // 2)
                options += struct.pack("!BBI", 59, 4, self.lease_seconds * 7 // 8)
            options += bytes((1, 4, 255, 255, 255, 0, 3, 4)) + GATEWAY4 + bytes((6, 4)) + GATEWAY4
            options += bytes((15, len(DOMAIN))) + DOMAIN.encode() + bytes((42, 4)) + GATEWAY4
            if self.classless:
                routes = b"\x00" + GATEWAY4 + bytes((24, 198, 51, 100)) + GATEWAY4
                options += bytes((121, len(routes))) + routes
        message = head + options + b"\xff"
        message += b"\0" * max(0, 300 - len(message))
        # RFC 2131 section 4.1: broadcast while the client has no address or asked for it.
        if ciaddr != b"\0" * 4 and not flags & 0x8000:
            return chaddr, ciaddr, message, chaddr
        return BROADCAST_MAC, BROADCAST4, message, chaddr


# ---- SNTP -----------------------------------------------------------------------

def ntp_timestamp(seconds: float) -> int:
    whole = int(seconds)
    return ((whole + NTP_UNIX_OFFSET) & 0xFFFFFFFF) << 32 | int((seconds - whole) * (1 << 32))


def ntp_answer(request: bytes, now: float) -> bytes | None:
    if len(request) < 48:
        return None
    version, mode = request[0] >> 3 & 7, request[0] & 7
    if mode != 3 or not 1 <= version <= 4:
        return None
    reference = ntp_timestamp(now - 16)
    stamp = ntp_timestamp(now)
    poll = struct.unpack("!b", request[2:3])[0]
    return struct.pack("!BBbbII4sQ8sQQ", 0 << 6 | version << 3 | 4, 2, poll, -20, 0x100, 0x100,
                       bytes((192, 0, 2, 254)), reference, request[40:48], stamp, stamp)


# ---- HTTP over TCP ------------------------------------------------------------------

class HttpConnection:
    """Passive TCP connection serving one HTTP/1.1 response, then FIN."""

    def __init__(self, server: "HttpServer", peer: tuple[bytes, int], sequence: int, options: bytes, window: int,
                 now: float) -> None:
        self.server, self.peer = server, peer
        self.iss = server.rng.randrange(1 << 32)
        self.snd_una = self.snd_nxt = (self.iss + 1) & 0xFFFFFFFF
        self.rcv_nxt = (sequence + 1) & 0xFFFFFFFF
        self.peer_window, self.peer_mss = window, 536
        at = 0
        while at < len(options):
            kind = options[at]
            if kind == 0:
                break
            if kind == 1:
                at += 1
                continue
            length = max(options[at + 1], 2) if at + 1 < len(options) else 2
            if kind == 2 and length == 4:
                self.peer_mss = struct.unpack("!H", options[at + 2:at + 4])[0]
            at += length
        self.state = "syn_received"
        self.request = bytearray()
        self.response = b""
        self.response_ready = False
        self.fin_sent = self.fin_acked = self.peer_fin = False
        self.rto, self.sent_at = 0.3, now
        self.cwnd = 4 * min(self.peer_mss, 1460)
        self.duplicates = 0
        self.retransmissions = 0
        self.path = ""

    def offset(self, sequence: int) -> int:
        return (sequence - self.iss - 1) & 0xFFFFFFFF

    def segment(self, flags: int, sequence: int, payload: bytes = b"", options: bytes = b"") -> bytes:
        guest_ip, guest_port = self.peer
        local = self.server.local
        header = struct.pack("!HHIIBBHHH", HTTP_PORT, guest_port, sequence & 0xFFFFFFFF, self.rcv_nxt,
                             (20 + len(options)) // 4 << 4, flags, 65535, 0, 0) + options
        body = header + payload
        value = (transport_checksum6(local, guest_ip, 6, body) if len(local) == 16
                 else transport_checksum4(local, guest_ip, 6, body))
        return body[:16] + struct.pack("!H", value) + body[18:]

    def syn_ack(self) -> bytes:
        return self.segment(0x12, self.iss, options=b"\x02\x04\x05\xb4")

    def receive(self, sequence: int, ack: int, flags: int, window: int, payload: bytes, now: float) -> list[bytes]:
        out: list[bytes] = []
        if flags & 0x04:
            self.state = "closed"
            return out
        if flags & 0x02:
            # A retransmitted SYN: the SYN-ACK was lost.
            if self.state == "syn_received":
                out.append(self.syn_ack())
            return out
        if not flags & 0x10:
            return out
        if self.state == "syn_received":
            if ack != (self.iss + 1) & 0xFFFFFFFF:
                return out
            self.state = "established"
        # Acknowledgement processing.
        in_flight = (self.snd_nxt - self.snd_una) & 0xFFFFFFFF
        sent_max = self.snd_max()
        advance = (ack - self.snd_una) & 0xFFFFFFFF
        if 0 < advance <= (sent_max - self.snd_una) & 0xFFFFFFFF:
            self.snd_una = ack
            if ((self.snd_nxt - self.snd_una) & 0xFFFFFFFF) > 0x7FFFFFFF:
                self.snd_nxt = self.snd_una
            self.duplicates = 0
            self.rto = 0.3
            self.sent_at = now
            self.cwnd = min(self.cwnd + min(advance, 1460), 65535)
            if self.fin_sent and self.snd_una == sent_max:
                self.fin_acked = True
        elif advance == 0 and in_flight and not payload and window == self.peer_window:
            self.duplicates += 1
            if self.duplicates == 3:
                # Fast retransmit of the first unacknowledged segment.
                self.retransmissions += 1
                self.server.stats["http_fast_retransmissions"] += 1
                out += self.transmit(now, start=self.snd_una, limit=1)
        self.peer_window = window
        # Data and FIN, accepted in order only; anything else draws a duplicate ACK.
        if payload or flags & 0x01:
            if sequence == self.rcv_nxt:
                if payload and not self.response_ready:
                    self.request += payload
                self.rcv_nxt = (self.rcv_nxt + len(payload)) & 0xFFFFFFFF
                if flags & 0x01:
                    self.rcv_nxt = (self.rcv_nxt + 1) & 0xFFFFFFFF
                    self.peer_fin = True
            out.append(self.segment(0x10, self.snd_nxt))
        if not self.response_ready and b"\r\n\r\n" in self.request:
            self.response, self.path = self.server.respond(bytes(self.request))
            self.response_ready = True
        out += self.transmit(now)
        return out

    def snd_max(self) -> int:
        end = (self.iss + 1 + len(self.response)) & 0xFFFFFFFF
        return (end + 1) & 0xFFFFFFFF if self.fin_sent else end

    def transmit(self, now: float, start: int | None = None, limit: int | None = None) -> list[bytes]:
        if self.state != "established" or not self.response_ready:
            return []
        out = []
        if start is not None:
            saved = self.snd_nxt
            self.snd_nxt = start
        sent = 0
        mss = min(self.peer_mss, 1460)
        while limit is None or sent < limit:
            offset = self.offset(self.snd_nxt)
            flight = self.offset(self.snd_nxt) - self.offset(self.snd_una)
            room = min(self.peer_window, self.cwnd) - flight
            if offset < len(self.response):
                if room <= 0:
                    break
                count = min(mss, room, len(self.response) - offset)
                fin = offset + count == len(self.response)
                flags = 0x18 | (0x01 if fin else 0)
                out.append(self.segment(flags, self.snd_nxt, self.response[offset:offset + count]))
                self.snd_nxt = (self.snd_nxt + count + (1 if fin else 0)) & 0xFFFFFFFF
                if fin:
                    self.fin_sent = True
                self.server.stats["http_segments_sent"] += 1
                sent += 1
                self.sent_at = now if not flight else self.sent_at
                if fin:
                    break
            elif offset == len(self.response) and not self.fin_sent:
                out.append(self.segment(0x11, self.snd_nxt))
                self.snd_nxt = (self.snd_nxt + 1) & 0xFFFFFFFF
                self.fin_sent = True
                sent += 1
                break
            else:
                break
        if start is not None and ((saved - self.snd_nxt) & 0xFFFFFFFF) < 0x80000000:
            self.snd_nxt = saved
        return out

    def tick(self, now: float) -> list[bytes]:
        if self.state != "established" or not self.response_ready or self.fin_acked:
            return []
        outstanding = self.snd_nxt != self.snd_una
        unsent = self.offset(self.snd_nxt) < len(self.response) or not self.fin_sent
        if now - self.sent_at < self.rto or not (outstanding or (unsent and self.peer_window == 0)):
            return []
        # Timeout: go back to SND.UNA with a one-segment window (RFC 5681);
        # with a zero window this is the persist probe.
        self.retransmissions += 1
        self.server.stats["http_timeouts"] += 1
        self.rto = min(self.rto * 2, 3.0)
        self.sent_at = now
        self.cwnd = min(self.peer_mss, 1460)
        self.snd_nxt = self.snd_una
        if self.offset(self.snd_una) < len(self.response):
            window = self.peer_window
            self.peer_window = max(window, 1)
            out = self.transmit(now, limit=1)
            self.peer_window = window
            return out
        if self.fin_sent:
            return [self.segment(0x11, self.snd_una)]
        return []


class HttpServer:
    def __init__(self, local: bytes, rng: random.Random, payload: bytes) -> None:
        self.local, self.rng, self.payload = local, rng, payload
        self.connections: dict[tuple[bytes, int], HttpConnection] = {}
        self.stats = {"http_connections": 0, "http_responses": 0, "http_segments_sent": 0, "http_timeouts": 0,
                      "http_fast_retransmissions": 0}
        self.served: list[dict] = []

    def respond(self, request: bytes) -> tuple[bytes, str]:
        line = request.split(b"\r\n", 1)[0].decode("ascii", "replace")
        parts = line.split(" ")
        path = parts[1] if len(parts) == 3 and parts[0] == "GET" else ""
        self.stats["http_responses"] += 1
        if path == "/payload.bin":
            body = self.payload
            head = f"HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: {len(body)}\r\n" \
                   "Connection: close\r\n\r\n"
            response = head.encode() + body
        elif path == "/chunked.bin":
            chunks = bytearray()
            at, sizes = 0, [1, 700, 4096, 333]
            index = 0
            while at < len(self.payload):
                size = sizes[index % len(sizes)]
                chunk = self.payload[at:at + size]
                chunks += f"{len(chunk):x}".encode() + (b";n=1" if index == 1 else b"") + b"\r\n" + chunk + b"\r\n"
                at += size
                index += 1
            chunks += b"0\r\nX-Trailer: done\r\n\r\n"
            response = b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n" + bytes(chunks)
        else:
            body = b"not found\n"
            response = f"HTTP/1.1 404 Not Found\r\nContent-Length: {len(body)}\r\nConnection: close\r\n\r\n".encode() + body
        self.served.append({"request": line, "path": path, "bytes": len(response)})
        return response, path

    def receive(self, source: bytes, segment: bytes, now: float) -> list[bytes]:
        checksum_value = (transport_checksum6(source, self.local, 6, segment) if len(source) == 16
                          else transport_checksum4(source, self.local, 6, segment))
        if len(segment) < 20 or checksum_value:
            return []
        sport, dport, sequence, ack, offset_byte, flags, window = struct.unpack("!HHIIBBH", segment[:16])
        header = (offset_byte >> 4) * 4
        payload = segment[header:]
        key = (source, sport)
        connection = self.connections.get(key)
        if flags & 0x02 and not flags & 0x10:
            if connection is None or connection.state == "closed" or (connection.fin_acked and connection.peer_fin):
                connection = HttpConnection(self, key, sequence, segment[20:header], window, now)
                self.connections[key] = connection
                self.stats["http_connections"] += 1
                return [connection.syn_ack()]
        if connection is None:
            if not flags & 0x04:
                # RST for a segment of no connection (RFC 9293 section 3.10.7.1).
                rst = HttpConnection(self, key, sequence, b"", 0, now)
                rst.rcv_nxt = (sequence + len(payload) + (1 if flags & 0x03 else 0)) & 0xFFFFFFFF
                return [rst.segment(0x14, ack if flags & 0x10 else 0)]
            return []
        return connection.receive(sequence, ack, flags, window, payload, now)

    def tick(self, now: float) -> list[tuple[bytes, bytes]]:
        frames = []
        for key, connection in self.connections.items():
            for segment in connection.tick(now):
                frames.append((key[0], segment))
        return frames


class ServicesPeer(Peer):
    def __init__(self, seed: int = 1, loss_percent: int = 0, reorder_percent: int = 0,
                 payload_size: int = 49152, dhcp: bool = True, lease_seconds: int = 600) -> None:
        super().__init__(seed=seed)
        self.fault_rng = random.Random(seed ^ 0xFA17)
        self.loss_percent, self.reorder_percent = loss_percent, reorder_percent
        self.payload = payload_bytes(payload_size)
        # `dhcp` False leaves DHCP unanswered (the client's static fallback).
        self.dhcp_enabled = dhcp
        self.dhcp = DhcpServer(lease_seconds)
        self.http4 = HttpServer(HTTP4, self.rng, self.payload)
        self.http6 = HttpServer(HTTP6, self.rng, self.payload)
        self.held: list[tuple[float, int, bytes]] = []
        self.serial = 0
        self.stats.update({"service_dropped_in": 0, "service_dropped_out": 0, "service_reordered": 0,
                           "dns_queries": 0, "dns_answers": 0, "ntp_requests": 0, "neighbour_advertisements_http6": 0,
                           "udp_unhandled": 0, "dhcp_unicast_from_lease": 0})

    @property
    def payload_sha256(self) -> str:
        return hashlib.sha256(self.payload).hexdigest()

    def service_stats(self) -> dict:
        merged = dict(self.stats)
        merged.update(self.dhcp.stats)
        for name, value in self.http4.stats.items():
            merged[name] = value + self.http6.stats[name]
        merged["http_served"] = self.http4.served + self.http6.served
        return merged

    # Faults ----------------------------------------------------------------------

    def drop_in(self) -> bool:
        if self.loss_percent and self.fault_rng.randrange(100) < self.loss_percent:
            self.stats["service_dropped_in"] += 1
            return True
        return False

    def emit(self, frames: list[bytes], now: float) -> list[bytes]:
        """Service frames towards the guest: loss, then reordering by holding back."""
        out = []
        for frame in frames:
            if self.loss_percent and self.fault_rng.randrange(100) < self.loss_percent:
                self.stats["service_dropped_out"] += 1
                continue
            if self.reorder_percent and self.fault_rng.randrange(100) < self.reorder_percent:
                self.stats["service_reordered"] += 1
                self.serial += 1
                self.held.append((now + self.fault_rng.uniform(0.02, 0.08), self.serial, frame))
                continue
            out.append(frame)
        return self.out(out)

    # Dispatch --------------------------------------------------------------------

    def ipv4(self, packet: bytes, now: float) -> list[bytes]:
        if len(packet) < 20 or packet[0] != 0x45 or checksum(packet[:20]):
            return []
        total = struct.unpack("!H", packet[2:4])[0]
        protocol, source, destination = packet[9], packet[12:16], packet[16:20]
        body = packet[20:total]
        if protocol == 17 and len(body) >= 8:
            return self.udp4(source, destination, body, now)
        if protocol == 6 and destination == HTTP4 and len(body) >= 4 and struct.unpack("!H", body[2:4])[0] == HTTP_PORT:
            if self.drop_in():
                return []
            frames = []
            for segment in self.http4.receive(source, body, now):
                self.identification += 1
                frames.append(ethernet(self.guest_mac, 0x0800, ipv4(HTTP4, source, 6, segment, self.identification)))
            return self.emit(frames, now)
        return super().ipv4(packet, now)

    def udp4(self, source: bytes, destination: bytes, body: bytes, now: float) -> list[bytes]:
        sport, dport, length, value = struct.unpack("!HHHH", body[:8])
        if length < 8 or length > len(body) or (value and transport_checksum4(source, destination, 17, body[:length])):
            return []
        payload = body[8:length]
        if dport == 67 and destination in (BROADCAST4, GATEWAY4):
            if not self.dhcp_enabled:
                self.stats["udp_unhandled"] += 1
                return []
            if self.drop_in():
                return []
            # A RENEWING request is unicast from the leased address (RFC 2131 4.4.5).
            if destination == GATEWAY4 and source == LEASE4:
                self.stats["dhcp_unicast_from_lease"] += 1
            reply = self.dhcp.reply(payload)
            if reply is None:
                return []
            mac, address, message, _ = reply
            self.identification += 1
            frame = ethernet(mac, 0x0800, ipv4(GATEWAY4, address, 17, udp(GATEWAY4, address, 67, 68, message),
                                               self.identification))
            return self.emit([frame], now)
        if destination != GATEWAY4 or dport not in (53, 123):
            self.stats["udp_unhandled"] += 1
            return []
        if self.drop_in():
            return []
        if dport == 53:
            self.stats["dns_queries"] += 1
            answer = dns_answer(payload)
        else:
            self.stats["ntp_requests"] += 1
            answer = ntp_answer(payload, time.time())
        if answer is None:
            return []
        if dport == 53:
            self.stats["dns_answers"] += 1
        self.identification += 1
        frame = ethernet(self.guest_mac, 0x0800, ipv4(GATEWAY4, source, 17, udp(GATEWAY4, source, dport, sport, answer),
                                                      self.identification))
        return self.emit([frame], now)

    def ipv6(self, packet: bytes) -> list[bytes]:
        if len(packet) >= 40 and packet[0] >> 4 == 6:
            length, next_header, hop_limit = struct.unpack("!HBB", packet[4:8])
            source, destination = packet[8:24], packet[24:40]
            body = packet[40:40 + length]
            if next_header == 58 and len(body) >= 24 and body[0] == 135 and hop_limit == 255 and \
                    body[8:24] == HTTP6 and not transport_checksum6(source, destination, 58, body) and \
                    source != bytes(16):
                # Neighbour solicitation for the HTTP host: it shares the gateway's link address.
                self.stats["neighbour_advertisements_http6"] += 1
                advert = struct.pack("!BBHI", 136, 0, 0, 0x60000000) + HTTP6 + b"\x02\x01" + GATEWAY_MAC
                return [ethernet(self.guest_mac, 0x86DD, icmp6(HTTP6, source, advert, 255))]
            if next_header == 6 and destination == HTTP6 and len(body) >= 4 and \
                    struct.unpack("!H", body[2:4])[0] == HTTP_PORT:
                now = time.monotonic()
                if self.drop_in():
                    return []
                frames = [ethernet(self.guest_mac, 0x86DD, ipv6(HTTP6, source, 6, segment))
                          for segment in self.http6.receive(source, body, now)]
                return self.emit(frames, now)
        return super().ipv6(packet)

    def tick(self, now: float) -> list[bytes]:
        frames = super().tick(now)
        if self.guest_mac is None:
            return frames
        service = []
        for guest, segment in self.http4.tick(now):
            self.identification += 1
            service.append(ethernet(self.guest_mac, 0x0800, ipv4(HTTP4, guest, 6, segment, self.identification)))
        for guest, segment in self.http6.tick(now):
            service.append(ethernet(self.guest_mac, 0x86DD, ipv6(HTTP6, guest, 6, segment)))
        frames += self.emit(service, now)
        due = [entry for entry in self.held if entry[0] <= now]
        if due:
            self.held = [entry for entry in self.held if entry[0] > now]
            frames += self.out([frame for _, _, frame in sorted(due)])
        return frames


class Net6Peer(ServicesPeer):
    """Force a conflict, a missed renewal and a DNS server reachable only by IPv6."""

    def __init__(self):
        super().__init__()
        self.dhcp = DhcpServer(lease_seconds=40, classless=True)
        self.stats.update(conflicts=0, renewal_lost=0, rebind=0, dns6=0, dns6_after_withdraw=0)
        self.lifetime = 1800

    def arp(self, packet):
        if len(packet) >= 28 and packet[14:18] == bytes(4) and packet[24:28] == LEASE4:
            self.stats["conflicts"] += 1
            mac = packet[8:14]
            reply = struct.pack("!HHBBH", 1, 0x0800, 6, 4, 2) + GATEWAY_MAC + LEASE4 + mac + bytes(4)
            return [ethernet(mac, 0x0806, reply)]
        return super().arp(packet)

    def router_advertisement(self, destination):
        body = super().router_advertisement(destination)[40:]
        option = struct.pack("!BBHI", 25, 3, 0, self.lifetime) + GATEWAY6
        return icmp6(GATEWAY6, destination, body[:2] + bytes(2) + body[4:] + option, 255)

    def withdraw(self):
        self.lifetime = 0
        return ethernet(bytes.fromhex("333300000001"), 0x86DD, self.router_advertisement(ALL_NODES))

    def udp4(self, source, destination, body, now):
        port = int.from_bytes(body[2:4], "big")
        if port == 53 and self.lifetime:
            return []
        if port == 67 and source == b"\xc0\x00\x02\x33" and body[20:24] == source:
            if destination == GATEWAY4:
                self.stats["renewal_lost"] += 1
                return []
            if destination == BROADCAST4:
                self.stats["rebind"] += 1
        return super().udp4(source, destination, body, now)

    def ipv6(self, packet):
        if len(packet) >= 60 and packet[6] == 17 and packet[24:40] == GATEWAY6:
            source, body = packet[8:24], packet[40:40 + int.from_bytes(packet[4:6], "big")]
            if len(body) < 20 or transport_checksum6(source, GATEWAY6, 17, body):
                return []
            sport, dport, size = struct.unpack("!HHH", body[:6])
            if dport != 53 or size != len(body):
                return []
            answer = dns_answer(body[8:])
            if not answer:
                return []
            self.stats["dns6"] += 1
            if not self.lifetime:
                self.stats["dns6_after_withdraw"] += 1
                return []

            def frame(payload):
                segment = udp(GATEWAY6, source, 53, sport, payload)
                return ethernet(self.guest_mac, 0x86DD, ipv6(GATEWAY6, source, 17, segment))
            # A retry should work even with a two-datagram receive queue.
            if self.stats["dns6"] > 2:
                return [frame(answer)]
            # Truncated data, a stale ID, then a duplicated valid response.
            return [frame(answer[:13]), frame(bytes((answer[0] ^ 1,)) + answer[1:]), frame(answer), frame(answer)]
        return super().ipv6(packet)


__all__ = ["Net6Peer", "ServicesPeer", "DhcpServer", "dns_answer", "ntp_answer", "payload_bytes", "udp", "ALL_NODES", "GATEWAY6"]
