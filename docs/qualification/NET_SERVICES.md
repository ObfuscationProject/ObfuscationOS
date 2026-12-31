# Network services

WT2.3, OS half (`feat/net-services-userland`), against kernel main 770b264
(module ABI 83, UAPI 0.17.0); DHCP-acquired addressing (`feat/net-config`)
against kernel `feat/net-config` (module ABI 84, UAPI 0.17.0). The kernel
half is [NET_PROBE](NET_PROBE.md) and kernel
`docs/qualification/NET_CORE.md`.

For current behavior and the dual-stack guest scenario see
[network services and Settings](astra-net6os.md). The ABI 83 and 84 results
below are historical.

Full and release images with the musl userland include `/etc/services`
and `/etc/protocols` alongside `/etc/passwd`. The files in `config/` select
common names from the IANA [service](https://www.iana.org/assignments/service-names-port-numbers/)
and [protocol](https://www.iana.org/assignments/protocol-numbers/) registries
and include conventional aliases. They are independent of PID 1's
`/etc/services.conf`.

## Programs

First-party static musl programs for the Linux personality (decision 0001),
in `apps/net/` over the protocol library `lib/netproto/`:

| Program | Does |
| --- | --- |
| `netd [-1] [-n N] [-c CONFIG]` | Reads `/etc/netd.conf` with the system override in `/etc/net.user`. Configures IPv4 through DHCP or a static policy. Probes leases, declines conflicts, renews at T1 and rebinds at T2. Applies saved IPv6 addresses, routers and privacy settings on supported kernels. Publishes both families in `/run/netd/state` and DNS servers in `/run/netd/resolv.conf`. `-1` exits after configuration and `-n N` after N renewals. |
| `resolve [-4\|-6] [-s SERVER] NAME...` | Checks literals and hosts before DNS. Queries A and AAAA concurrently over IPv4 and IPv6. Refreshes advertised recursive servers and orders destinations using RFC 6724. Reports CNAME chains, NXDOMAIN and NODATA. |
| `sntp [-n] [-t MS] [-a N] [SERVER]` | SNTPv4 query. Use `-n` to measure without setting the clock. Setting `CLOCK_REALTIME` requires administrator rights. The server defaults to netd's `ntp`. |
| `ip [-4\|-6] {addr\|route\|link} [show]`, `ip addr {add\|del} A/N [dev D]`, `ip addr flush dev D`, `ip route {add\|del} {default\|A/N} [via G] [dev D] [metric M]`, `ip link set [dev] D {up\|down}` | Shows link attributes, IPv4, IPv6 addresses and flags, advertised routes and recursive servers with remaining lifetimes. Changes through interface ioctls require root and apply to IPv4 addresses and routes or link state. Older kernels retain the UDP source address fallback. |
| `ip [-4\|-6] probe ADDRESS PORT` | Tests a numeric destination with a three-second TCP connect deadline. |
| `fetch [-4\|-6] [-o FILE] [-s SHA256] [-t S] URL` | HTTP/1.1 GET by name over nonblocking TCP with poll and staggered connection attempts across families, Content-Length, chunked and close-delimited bodies; SHA-256 of the body, compared with `-s`. The output and private sibling path (directory prefix plus nine bytes) must fit 255 bytes. A private sibling directory holds the download until HTTP 200, complete framing, digest, fsync and close succeed. New files use 0600. Replacing a regular file preserves its ordinary permission bits (0777 mask), even with a restrictive umask. Other destination types are refused. |

Settings uses a separate [configuration invocation](astra-net6os.md#network-configuration)
of `netd --configure` through the administrator service. It writes a saved
policy. The service command above runs the client.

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
  hashes). Release links discard debug information and local file symbols
  before the driver sets and verifies the Linux ELF marker. The manifest
  hashes those final bytes and `admit()` rechecks them. ppc compiles with the pinned clang 18
  frontend, as the ports do.
- **Images**: `xmake f --net_services_build=DIR
  --net_services_manifest_sha256=HEX` adds the programs to `/bin` and
  `/etc/netd.conf` of the full and release trees (`tools/stage_rootfs.py`).
  The full tree keeps the test addresses in `config/netd.conf`. The release
  stages `config/netd-product.conf` and gets its NTP server from DHCP.
  The rescue tree stays okcrt-only, and the console login product, whose
  admission is an exact inventory, refuses them. Default images are unchanged.
- **Fixture**: `xmake -b net-services-fixture-image` is the `net_probe`
  distribution with the programs (debug sections stripped) and
  `/etc/netd.conf` in its rescue root, without `/etc/resolv.conf`
  (`tools/package_net_services_fixture.py`).
  With wired modules enabled the fixture also builds a one-connection
  [test listener](WIRED_NICS.md) from the pinned build's musl inputs.
  This program stays out of distribution roots.
- **DHCP fixture**: `xmake -b net-services-dhcp-fixture-image` is the same
  fixture built with `OS_NET_DHCP`: the extension activates the link without
  IPv4 (`fixtures/net-services-dhcp/distro`), the kernel link probe checks the
  link and IPv6 only, and netd must acquire and apply the address.
- Graphical images and console-only `rootfs-desktop` images supervise
  netd when built with networking. The separate native console-login
  product keeps its local okcrt resolver and excludes netd.

## DHCP-acquired addressing (module ABI 84)

Against kernel main 770b264 (module ABI 83) every profile printed

```text
netd: dhcp: unavailable bind-port-68=EACCES so-broadcast=ENOTSOCK broadcast-send=ENETUNREACH
```

and fell back to the static link, because the kernel refused privileged
ports even for root, had no UDP setsockopt or broadcast egress, always sent
from the configured address and had no user-space interface configuration.
Kernel `feat/net-config` (module ABI 84, kernel NET_CORE "Interface
configuration and the DHCP transport") lifts all of them: root binds port
68, `SO_BROADCAST` admits 255.255.255.255 and the subnet broadcast (EACCES
without it), datagrams leave from 0.0.0.0 while the interface has no
address, blocking UDP sends work, and the Linux interface and routing
ioctls (`SIOCSIFADDR`, `SIOCSIFNETMASK`, `SIOCSIFFLAGS`, `SIOCADDRT`,
`SIOCDELRT` and their reads) configure the interface for root. The validator for that run
required ABI 84 and refused 83 and 85.

- netd's transport is a UDP socket bound to 0.0.0.0:68 with `SO_BROADCAST`.
  DISCOVER and REQUEST set the BROADCAST flag, so the server broadcasts its
  answers: as on Linux, the kernel delivers only limited broadcasts while the
  interface has no address. A renewal is a unicast REQUEST from the lease to
  the server at T1 and its ACK a unicast to the lease; rebinding broadcasts
  at T2.
- netd applies the lease (or the static fallback): the interface up, the
  address and prefix when they differ (`SIOCSIFADDR`, `SIOCSIFNETMASK`;
  the kernel then flushes the IPv4 routes, as Linux does), then the default
  route (`SIOCADDRT`; EEXIST is fine). It reports `applied` once
  `SIOCGIFADDR`/`SIOCGIFNETMASK` return the address, otherwise the failed
  request and its errno, and writes the name servers to
  `/run/netd/resolv.conf`. Full and release roots with netd link
  `/etc/resolv.conf` to `../run/netd/resolv.conf`. The link can dangle
  until first publication. An administrator can replace the link with a
  regular file for a static override. The separate rescue archive fixture
  still exercises the fallback path.
- This exposes the configuration to stock musl. DNS replies still require
  Internet `recvmsg` with source addresses in the kernel. Check a DNS-only
  name with `getaddrinfo` after that change, including after lease renewal.
  A successful `fetch` uses the OS resolver and does not test that path.
- Reconfiguration and open sockets: a socket bound to the wildcard follows
  the new address; one bound or connected to the old address stops
  receiving and its sends are EINVAL; a TCP connection on the old address
  times out by retransmission (kernel NET_CORE). Every renewal refreshes
  the lease details, gateway, DNS, search domain and NTP servers, even at
  the same address. If the address and prefix stay put, netd removes a
  changed or withdrawn default gateway with `SIOCDELRT` before applying
  the new route.
- A router or classless route the kernel refuses is reported and left out
  of the state. The address, the other routes and DNS stay. Unusable
  routers (0.0.0.0, the own address) are skipped. A /32 lease reaches its
  router through a host route.
- A server that offers an address and then refuses or ignores the request
  `dhcp-attempts` times counts as a failure, with a growing pause between
  the attempts.
- A static address that could not be applied is tried again after the same
  growing pauses as DHCP. An invalid `/etc/net.user` is reported and
  ignored in favour of the image configuration.
- On lease loss netd clears the address (`SIOCSIFADDR 0.0.0.0`) and
  publishes the static fallback. Without one it publishes `method none`,
  clears dynamic resolver entries and retries DHCP.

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

`dhcp=False` leaves DHCP unanswered and `lease_seconds` shortens the lease;
`dhcp_unicast_from_lease` counts renewals sent unicast from the lease.
`--loss N` drops N percent of service packets (UDP to those ports, TCP port
80) in each direction; `--reorder N` holds N percent of the peer's service
frames back for 20-80 ms so that later frames overtake them. ARP, ICMP and the
link probe's echo are not disturbed.

## Gate

`scripts/test_net_services.py --arch A --qemu Q --kernel K --package P
--rootfs R --output D [--loss N] [--reorder N] [--require-dhcp [--renew] |
--no-dhcp-server]` boots the fixture on a socket netdev (ppc on its native
e500v2 profile), waits for the kernel link probe, then types each step at
the shell and checks its output:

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

- `--require-dhcp` (with the DHCP fixture, which boots unconfigured): the
  netd step must show a DHCP lease of 192.0.2.50/24 that the kernel runs.
- `--renew`: the peer's lease is 30 s (T1 15 s) and a ninth step,
  `/bin/netd -n 1`, must report `dhcp: lease renewed`.
- `--no-dhcp-server`: DHCP is unanswered and netd must apply its static
  fallback (192.0.2.2/24) through the ioctls.
- Without either, netd may take either path; on the static fixture it now
  takes the lease too (the address moves from 192.0.2.2 to 192.0.2.50).
- `--linux-driver [virtio_net|e1000e]` (x86_64 and aarch64, for an image
  built with `--linux_network_driver` and a kernel with the driver domain):
  the guest gets the card that this driver is for, a virtio one where the
  domain looks for it. The run passes only if the kernel reported
  `OK_LIBLINUX net=attached`. It combines with every other option.

`result.json` keeps every step's output, netd's DHCP line, the required
method, the peer's counters (drops, reorders, TCP timeouts, served requests,
unicast renewals) and the input hashes.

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
  (`tests/tools/test_rootfs_profiles.py`);
- the `ip` change command parser (`tests/net/netcfg_tests.c` over
  `apps/net/netcfg_parse.c`, ASan and UBSan);
- the peer's DHCP switches (no server, a 30 s lease, unicast renewal
  accounting) and the gate's netd checks (DHCP, static fallback, renewal).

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

### DHCP-acquired addressing (`feat/net-config`)

OS 411bd82 against kernel `feat/net-config` 0940a47 SDKs (module ABI 84,
debug), single-CPU QEMU 10.2 TCG, the programs rebuilt per profile. Per
profile: the static fixture clean and with `--loss 10 --reorder 10`; the
DHCP fixture with `--require-dhcp` clean and lossy and with
`--require-dhcp --renew`; on x86_64, arm32 and ppc also `--no-dhcp-server`
on the DHCP fixture and `scripts/test_net_probe.py` on the `net_probe` image
(clean, `--tcp-loss 10`); on every profile `xmake qemu-distro --fs=simplefs
--require-native` on the default image. At most four QEMU instances at once.

| Profile | Static, clean / lossy | DHCP, clean (fetch ms: v4 / chunked / v6) | DHCP, 10 % loss + 10 % reorder (fetch ms) | DHCP renew | Fallback | net_probe | qemu-distro |
| --- | --- | --- | --- | --- | --- | --- | --- |
| i386 | 8/8, 8/8 | 8/8 (216 / 122 / 203) | 8/8 (6447 / 4613 / 5739) | 9/9 | - | - | pass |
| x86_64 | 8/8, 8/8 | 8/8 (113 / 144 / 245) | 8/8 (5935 / 4475 / 7704) | 9/9 | 8/8 | pass, pass | pass |
| aarch64 | 8/8, 8/8 | 8/8 (91 / 82 / 85) | 8/8 (6354 / 4209 / 10949) | 9/9 | - | - | pass |
| arm32 | 8/8, 8/8 | 8/8 (116 / 117 / 112) | 8/8 (6383 / 4233 / 10962) | 9/9 | 8/8 | pass, pass | pass |
| rv64 | 8/8, 8/8 | 8/8 (87 / 84 / 80) | 8/8 (6344 / 4197 / 10949) | 9/9 | - | - | pass |
| rv32 | 8/8, 8/8 | 8/8 (117 / 121 / 120) | 8/8 (6379 / 4236 / 11015) | 9/9 | - | - | pass |
| loongarch64 | 8/8, 8/8 | 8/8 (868 / 201 / 187) | 8/8 (6335 / 4190 / 10920) | 9/9 | - | - | pass |
| mips | 8/8, 8/8 | 8/8 (123 / 160 / 110) | 8/8 (6394 / 4227 / 10965) | 9/9 | - | - | pass |
| mips64 | 8/8, 8/8 | 8/8 (125 / 131 / 118) | 8/8 (6385 / 4219 / 10946) | 9/9 | - | - | pass |
| ppc | 8/8, 8/8 | 8/8 (209 / 225 / 198) | 8/8 (6994 / 4920 / 8609) | 9/9 | 8/8 | pass, pass | pass |

- Every DHCP and static run printed `netd: dhcp: bound server 192.0.2.1 lease 600`
  (30 with `--renew`) and `netd: configured eth0 dhcp 192.0.2.50/24 gateway
  192.0.2.1 dns 192.0.2.1 ntp 192.0.2.1 applied`; `ip addr` showed
  `inet 192.0.2.50/24 brd 192.0.2.255 scope global eth0 (dhcp)` and
  `ip route` `default via 192.0.2.1 dev eth0 proto dhcp`. On the static
  fixture netd now takes the same lease, replacing the boot address
  192.0.2.2.
- Each renewal step counted one REQUEST sent unicast from 192.0.2.50 to the
  server (`dhcp_unicast_from_lease` 1) and printed `netd: dhcp: lease
  renewed` after T1 (about 15 s). The fallback runs printed `netd: dhcp:
  no-answer attempts=3` and applied 192.0.2.2/24 on the unconfigured link.
- The lossy DHCP runs dropped 32-39 service packets towards the guest and
  27-30 from it and held back 40-42 peer frames.
- `qemu-distro` reported `OK_USERLAND scope=hardware acceptance=pass
  shell_pipeline=pass`, the link probe `OK_NET_PROBE scope=hardware
  result=pass link=1 arp=1 ping4=1 ipv6=1 ping6=1 tcp=1`.
- In the first matrix two ppc runs, started together while the host ran the
  kernel hosted suite, stopped transmitting: `--renew` timed out in its
  ninth step (`netd-renew timeout` after `configured ... applied`, no
  renewal sent) and `--no-dhcp-server` in its first (`netd timeout` after
  two DISCOVERs). Neither reproduced in ten reruns (two of each at once,
  four `--renew` at once under 22 busy host loops, and the full ppc lane
  set again, which is the ppc row above); a static-fixture netd without a
  server and a traced netd on the DHCP fixture also completed. The cause
  is not established; a guest that stops making progress during a long
  idle poll on ppc stays an open item to watch.

- Hosted: the OS unittest discovery (`tests/tools`, 152 modules, 1424
  tests, one process per module) passes with the x86_64, arm32 and ppc
  ABI 84 SDKs except, as before, `test_linux_stat_oracle` (no tests of its
  own) and `test_tool_discovery`: the new gate checks loaded
  `scripts/test_net_services.py` at import and its `sys.path` made the
  aggregate discovery import `scripts/test_net_socketcall.py`; with the gate
  loaded in `setUpClass` (9c79f16) both modules pass on the three SDKs.

Receipts: ObfuscationEvidence
`receipts/ObfuscationOS@411bd82/feat/net-config/` (`device-matrix`,
`device-matrix-ppc-rerun`, `hosted`) and
`receipts/ObfuscationKernel@0940a47/feat/net-config/`.

## Limits

- One IPv4 address per interface. The IPv4 view cannot enumerate arbitrary
  routes added by hand. The IPv6 route dump is read-only.
- DHCPv6, DHCP INFORM and persistent DHCP leases across boots.
- DNS over TCP after truncation and search suffix expansion in the OS stub.
  HTTPS uses the separate HTTPS client.

- `sntp` steps the clock once; there is no slewing daemon (`timed` keeps the
  native time service).
