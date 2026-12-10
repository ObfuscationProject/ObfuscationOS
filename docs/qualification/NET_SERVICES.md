# Network services

WT2.3, OS half (`feat/net-services-userland`), against kernel main 770b264
(module ABI 83, UAPI 0.17.0). The kernel half is
[NET_PROBE](NET_PROBE.md) and kernel `docs/qualification/NET_CORE.md`.

## Programs

First-party static musl programs for the Linux personality (decision 0001),
in `apps/net/` over the protocol library `lib/netproto/`:

| Program | Does |
| --- | --- |
| `netd [-1] [-c CONFIG]` | Reads `/etc/netd.conf`. Runs the DHCPv4 client when `dhcp yes`, else (or without a lease) falls back to the static configuration. Publishes `/run/netd/state` (read by `ip` and `sntp`) and `/run/netd/resolv.conf`. `-1` configures once; otherwise it stays to renew the lease or retry DHCP every `dhcp-retry-s`. |
| `resolve [-4\|-6] [-s SERVER] NAME...` | Address literal, then `/etc/hosts`, then DNS A and AAAA over UDP to the servers of `/etc/resolv.conf` (or netd's file when it is absent), with the `timeout` and `attempts` options; CNAME chains, NXDOMAIN and NODATA are reported. |
| `sntp [-n] [-t MS] [-a N] [SERVER]` | SNTPv4 query; steps `CLOCK_REALTIME` with `clock_settime` by the measured offset. The server defaults to netd's `ntp`. |
| `ip [-4\|-6] {addr\|route\|link} [show]` | iproute2-style views. Addresses are the kernel's own: the source address it selects for the gateway, for a link-local and for a global IPv6 destination (a connected UDP socket sends nothing). netd's state adds prefix, gateway, method and hardware address. |
| `fetch [-4\|-6] [-o FILE] [-s SHA256] [-t S] URL` | HTTP/1.1 GET by name over nonblocking TCP with poll, every address in turn; Content-Length, chunked and close-delimited bodies; SHA-256 of the body, compared with `-s`. |

The library is pure functions over caller buffers (no system calls,
allocation, floating point or stdio): DHCPv4 messages and the RFC 2131
client state machine (retransmission 4 s doubling to 64 s with jitter, T1
unicast renewal, T2 broadcast rebinding, expiry, NAK), DNS queries and
replies (ID and question matching, bounded backward-only compression
pointers, CNAME chains of at most eight links), SNTPv4 timestamps and reply
validation (originate echo, Kiss-o'-Death, unsynchronized servers),
HTTP/1.1 framing and SHA-256. Program output avoids stdio formatting, so no
floating point reaches the link and MIPS64 needs no binary128 runtime.

- **Build**: `xmake net-services-build --arch=A --mode=M --musl-build=DIR
  --toolchain=DIR [--ppc-clang=FILE] --out=NEW` (`tools/build_net_services.py`)
  compiles through `tools/musl_cc.py` with the driver profile of the ports and
  records `manifest.json` (sources, toolchain, commands, ELF identities, file
  hashes); `admit()` rechecks it. ppc compiles with the pinned clang 18
  frontend, as the ports do.
- **Images**: `xmake f --net_services_build=DIR
  --net_services_manifest_sha256=HEX` adds the programs to `/bin` and
  `/etc/netd.conf` of the full and release trees (`tools/stage_rootfs.py`).
  The rescue tree stays okcrt-only, and the console login product, whose
  admission is an exact inventory, refuses them. Default images are unchanged.
- **Fixture**: `xmake net-services-fixture-image` is the `net_probe`
  distribution with the programs (debug sections stripped) and
  `/etc/netd.conf` in its rescue root, without `/etc/resolv.conf`
  (`tools/package_net_services_fixture.py`).
- netd is not in a service manifest yet (WT3.5 integrates it), and the
  okcrt `resolved` keeps serving the console login product: its executable
  hashes are part of that product's admission.

## Kernel limits found (module ABI 83)

The guest runs DHCP's transport and reports each refusal; on all ten
profiles netd prints

```text
netd: dhcp: unavailable bind-port-68=EACCES so-broadcast=ENOTSOCK broadcast-send=ENETUNREACH
```

and falls back to the static configuration, which the kernel already runs:

- **No privileged UDP ports.** `bind` to 0.0.0.0:68 is EACCES for every
  caller, root included: `src/user/linux_udp_operation_body.hpp` refuses any
  port 1-1023 (IPv4 line 463, IPv6 line 564), and
  `NativeUdpService::bind` (`src/net/native_udp.cpp` line 167) refuses
  `port < 1024`. A DHCP client cannot receive on port 68.
- **No `SO_BROADCAST`, no limited broadcast.** setsockopt on a UDP socket is
  ENOTSOCK (NET_CORE "Not yet"); sendto 255.255.255.255:67 is ENETUNREACH
  because `NativeUdpService::reachable` asks `EthernetInterface::routable`,
  which admits unicast destinations only. The interface can frame broadcast
  egress (`interface.hpp`), but no socket path reaches it.
- **No unspecified source.** IPv4 datagrams always carry the configured
  address (`NativeUdpService::local_source`), so a DISCOVER from 0.0.0.0 is
  impossible even with the two limits above lifted.
- **No interface configuration from user space.** The interface is
  configured once, when the network activates, from
  `KernelExtension::network_interface` (`Kernel::activate_network`);
  `EthernetInterface::configure` refuses a second configuration and there is
  no ioctl, netlink or native call to add or remove addresses or routes. A
  lease therefore cannot be applied, `ip addr add` and friends are
  EOPNOTSUPP, and netd reports `not-applied` for a lease whose address
  differs from the kernel's.
- **Blocking UDP calls.** sendto/recvfrom on a blocking UDP socket is
  EOPNOTSUPP (`linux_udp_operation_body.hpp` line 451; "Linux calls are
  immediate"), so every program uses `O_NONBLOCK` and poll.

The DHCP client and the peer's DHCP server are exercised by the hosted
interoperability tests below; the guest gate runs DHCP's transport and checks
the fallback. Lifting the four limits is kernel work (module ABI change).

## Scripted peer

The pinned QEMU 10.2 has no user-mode networking, so
`tools/net_services_peer.py` stands in for the network. It extends the
link-probe peer (ARP, ICMP, router and neighbour advertisements, the TCP echo
of the kernel link probe) with:

- a DHCPv4 server on 192.0.2.1:67 (DISCOVER/OFFER, REQUEST/ACK or NAK,
  INFORM, RELEASE; leases 192.0.2.50 with mask, router, DNS, domain and NTP);
- a DNS server on 192.0.2.1:53: `files.example.test` A 192.0.2.100 (TTL 300)
  and AAAA 2001:db8:1::100 (TTL 600), `www.example.test` CNAME to it, NXDOMAIN
  otherwise, answers with compression pointers;
- an SNTP server on 192.0.2.1:123 (stratum 2) serving the host's time;
- an HTTP/1.1 server on 192.0.2.100:80 and [2001:db8:1::100]:80 over its own
  TCP (retransmission timer with backoff, fast retransmit, slow start,
  persist probes; neighbour advertisements for the IPv6 host): `/payload.bin`
  with Content-Length and `/chunked.bin` in chunks of 1, 700, 4096 and 333
  bytes with an extension and a trailer, both a 49152-byte deterministic
  payload (SHA-256 `dba16331...90db`).

`--loss N` drops N percent of service packets (UDP to those ports, TCP port
80) in each direction; `--reorder N` holds N percent of the peer's service
frames back for 20-80 ms so that later frames overtake them. ARP, ICMP and the
link probe's echo are not disturbed.

## Gate

`scripts/test_net_services.py --arch A --qemu Q --kernel K --package P
--rootfs R --output D [--loss N] [--reorder N] [--require-dhcp]` boots the
fixture on a socket netdev (ppc on its native e500v2 profile), waits for the
kernel link probe, then types each step at the shell and checks its output:

| Step | Command | Checked |
| --- | --- | --- |
| netd | `/bin/netd -1` | a configuration line with gateway, DNS and NTP, `applied` (the kernel runs the address) |
| ip-addr | `/bin/ip addr` | 192.0.2.2/24, the SLAAC and link-local IPv6 addresses, the MAC |
| ip-route | `/bin/ip route` | default via 192.0.2.1, the connected /24 |
| resolve | `/bin/resolve files.example.test localhost missing.example.test` | A and AAAA from the DNS server, localhost from `/etc/hosts`, NXDOMAIN |
| sntp | `/bin/sntp` | stratum 2 measurement; the clock set within 10 s of host time |
| fetch-ipv4 | `/bin/fetch -4 -s SHA http://files.example.test/payload.bin` | connected by name, 200, 49152 bytes, SHA-256 verified |
| fetch-chunked-cname | `/bin/fetch -4 -s SHA http://www.example.test/chunked.bin` | the same through the CNAME, chunked |
| fetch-ipv6 | `/bin/fetch -6 -s SHA http://files.example.test/payload.bin` | the same over IPv6 |

`result.json` keeps every step's output, netd's DHCP line, the peer's counters
(drops, reorders, TCP timeouts, served requests) and the input hashes.
`--require-dhcp` makes the gate fail unless netd bound a lease; it cannot pass
until the kernel limits above are lifted.

## Hosted tests (scope=model)

`tests/tools/test_net_services.py`, in the OS unittest discovery, never boots
a guest:

- `tests/net/netproto_tests.c`: 233 checks with ASan and UBSan (address and
  name text, hosts and resolv.conf, DNS vectors including truncation at every
  byte, pointer loops and CNAME loops, DHCP encoding, option overload and RFC
  3396 concatenation, the client state machine through T1, T2, expiry, NAK and
  bounded attempts, NTP era conversion and offsets, HTTP framing byte by byte
  and its error cases, SHA-256 vectors);
- the C codecs against the peer's servers through `tests/net/netproto_cli.c`:
  a DHCP exchange with a lost DISCOVER, binding and a unicast renewal; a NAK
  and exhausted attempts; DNS A, AAAA, CNAME, NXDOMAIN and a mismatched ID;
  an SNTP offset of 1000.25 s; HTTP Content-Length, chunked, 404 and truncated
  bodies;
- the peer's TCP sender against a model receiver that loses and reorders 0,
  10 and 25 percent;
- build admission, and the full/release staging and its refusals
  (`tests/tools/test_rootfs_profiles.py`).

## Results

OS 174dd16, kernel main 770b264 SDKs (debug), single-CPU QEMU 10.2 TCG,
the musl programs built with `ObfuscationKernel/toolchains` and musl 1.2.5.
Per profile: `xmake net-services-build`, `xmake -b
net-services-fixture-image`, `xmake -b rootfs-simplefs`, then
`scripts/test_net_services.py` clean and with `--loss 10 --reorder 10`; on
x86_64, arm32 and ppc also `scripts/test_net_probe.py` on the `net_probe`
image (clean, `--tcp-loss 10`); on every profile `xmake qemu-distro
--fs=simplefs --require-native` on the default image. At most four QEMU
instances at once.

| Profile | Gate, clean (fetch ms: v4 / chunked / v6) | Gate, 10 % loss + 10 % reorder | net_probe | qemu-distro |
| --- | --- | --- | --- | --- |
| i386 | 8/8 (87 / 81 / 85) | 8/8 (4916 / 5364 / 8260) | - | pass |
| x86_64 | 8/8 (74 / 72 / 82) | 8/8 (4927 / 5470 / 6114) | pass, pass | pass |
| aarch64 | 8/8 (104 / 93 / 100) | 8/8 (4946 / 5381 / 8280) | - | pass |
| arm32 | 8/8 (116 / 103 / 104) | 8/8 (4949 / 5412 / 8300) | pass, pass | pass |
| rv64 | 8/8 (86 / 88 / 82) | 8/8 (4913 / 5362 / 8267) | - | pass |
| rv32 | 8/8 (130 / 116 / 122) | 8/8 (4971 / 5392 / 8303) | - | pass |
| loongarch64 | 8/8 (71 / 60 / 64) | 8/8 (4890 / 5340 / 8238) | - | pass |
| mips | 8/8 (93 / 92 / 97) | 8/8 (4944 / 5385 / 8279) | - | pass |
| mips64 | 8/8 (122 / 113 / 113) | 8/8 (4996 / 5400 / 8290) | - | pass |
| ppc | 8/8 (120 / 99 / 110) | 8/8 (4956 / 5387 / 8281) | pass, pass | pass |

- The lossy runs dropped 30-35 service packets from the guest and 29-38 to
  it and held back 37-43 peer frames; the peer's TCP recovered by 39-45
  retransmission timeouts. The fault generator is seeded, so most profiles
  saw the same pattern. Every fetch verified SHA-256
  `dba163312de03d77c5ff85d74aa78cf196e259fca061316124b4bbf8b5ea90db`.
- `sntp` stepped every guest clock from 1970 to within the 10 s tolerance of
  host time. The delay it reports is `+0.000 ms` on every profile: the
  guest's `CLOCK_REALTIME` read the same value before and after the exchange.
- `qemu-distro` reported `OK_USERLAND scope=hardware acceptance=pass
  shell_pipeline=pass` everywhere. On x86_64 the first attempt failed before booting:
  xmake's execv of `tools/kernel_sdk.py validate` returned -1 while the
  host's python3 was segfaulting (also in other workloads); the rerun
  passed.
- Hosted: the OS unittest discovery (`tests/tools`, 152 modules, 1408 tests,
  which include `tests/tools/test_net_services.py` and the staging tests)
  passes with the x86_64, arm32 and ppc SDKs. It ran one process per module:
  the host's python3 segfaulted twice inside single-process discovery runs,
  at different tests (the same crash appears in dmesg for other workloads).

Receipts: ObfuscationEvidence
`receipts/ObfuscationOS@174dd16/feat/net-services-userland/` (`device-matrix`,
`hosted`).

## Not yet

- DHCP-acquired addressing on the guest (the kernel limits above): the gate
  runs with the static fallback, and `--require-dhcp` stays a future switch.
- netd as a supervised service and the replacement of the okcrt `resolved`
  in the console login product (WT3.5).
- DNS over TCP after a truncated reply, search domains, IPv6 name servers
  in the gate, HTTPS, redirects.
- `sntp` steps the clock once; there is no slewing daemon (`timed` keeps the
  native time service).
