# Network services and Settings

The distribution consumes a matching exported SDK. Module ABI 108 alone
does not identify the layout of the paired kernel's network objects.
Rebuild the SDK and distribution together. The older SDK and kernels
remain useful for the compatibility checks below.

## Network configuration

In Settings open Network. Status lists the active addresses, default
routers and DNS servers. The panel summarizes the first address and
router of each family. IPv6 entries come from usable address records
and include temporary and deprecated flags in Settings. Taking the
interface down (`ip link set eth0 down`) clears the published
configuration. An unplugged cable keeps it, and Settings shows Cable
unplugged. A link-local address alone gives no assurance of Internet
access.

The IPv4 and IPv6 tabs edit one address with prefix, one router and
one DNS server per family. Leave IPv4 blank for the image policy
(DHCP in both shipped configurations). Save uses the administrator
service's authenticated RUN request. The only program and arguments
constructed by the page have this form, with empty strings for omitted
fields.

```text
/bin/netd --configure auto|on|off yes|no ADDRESS4/PREFIX ROUTER4 DNS4 ADDRESS6/PREFIX ROUTER6 DNS6
```

The second switch requests temporary addresses. The root process checks
the literals, replaces /etc/net.user by rename, syncs the directory and
clears the first-login offline marker. The ordinary netd service watches
for replacement. An explicit alternative configuration via `-c` bypasses
the override. IPv4 and DNS changes take effect on reconfiguration.
Settings > System > Network can also switch IPv4 temporarily during
acquisition, probing, renewal or retry. Temporary DHCP retains saved IPv6
and DNS settings and uses the image's fallback address. A new saved policy
supersedes this override.
The runtime DNS selector points to manual.conf or lease.conf in /run/netd.
Lease changes refresh lease.conf while preserving the manual selection.

In an OS_NET_DHCP image the boot extension reads the root-owned policy.
With the Astra 5 IPv6 controls, netd also applies changes at runtime under
`/proc/sys/net/ipv6/conf/eth0`. Auto and On enable IPv6 and router
advertisements. Privacy requests `use_tempaddr=2` to prefer temporary
addresses. Off withdraws the manual entries, disables IPv6 and excludes
IPv6 DNS servers from the generated list. Saved entries return when
re-enabled. An unavailable entropy source can prevent privacy activation.

On link up netd compares the saved address, prefix and router with the
kernel dumps and its per-boot ownership file `/run/netd/owned6`. The file
survives service restarts. Clearing the manual fields removes the managed
entries. Advertised routes and independently assigned addresses remain.
The manual default uses metric 100. With a manual address, the router
waits for duplicate address detection (DAD). The running service checks
again on subsequent publications. A one-shot run can exit during DAD.

The Status tab shows usable addresses and observed routers. In
`/run/netd/state`, `manual6 pending` means the change awaits confirmation,
`duplicate` means DAD failed and `applied` confirms the requested entries.
Operation failures include `error6` with the operation and errno. A save
confirms the file change only. Older kernels report `controls6 unsupported`
and `manual6 unsupported` for manual entries. They still use the boot
policy for IPv6 and privacy. IPv6 DNS works independently.

## Lease and resolver behavior

The DHCP client checks a new ACK with ioctl 0x89f0 before assignment.
EAGAIN continues probing. EADDRINUSE broadcasts DHCPDECLINE with
the selected server and candidate and delays new discovery by ten
seconds. Unsupported requests preserve legacy acquisition. Other
errors and probe timeouts prevent assignment. Renewals use unicast at
T1 and broadcast at T2. Late ACKs after lease expiry cannot revive
the lease. Option 121 replaces option 3, even without a default. Up
to 15 classless routes fit beside the connected subnet. Direct routes
precede gateways. Changes at renewal remove obsolete routes. Lease
loss clears the IPv4 configuration and restores any image fallback.
Taking the interface down or changing the policy closes the old transport
and restarts acquisition.

Without route multicast netd samples the carrier once per second, so a
shorter interruption can pass unseen. When the cable is back it asks
for the held address again
(RFC 2131 INIT-REBOOT). A refusal, or no answer to `dhcp-attempts`
requests, starts a new acquisition at once. Without a lease the DHCP
retry follows at once instead of after its pause. The kernel solicits
routers itself; IPv6 routes, name servers and preferred addresses that no
router repeats within 15 seconds go away. This needs a driver that reports
its carrier: the wired drivers and virtio-net do.

Netd refreshes stable IPv6 snapshots every five seconds and only
rewrites changed files. Link changes and route notifications trigger
earlier refreshes. See [Idle wakeups](IDLE_WAKEUPS.md) for fallbacks.
It interleaves DHCP and advertised recursive
servers in the three resolver slots, removing duplicates. Manual DNS
replaces automatic servers. A regular administrator-supplied
`/etc/resolv.conf` retains priority over the generated file.

The shared OS resolver in `apps/net/net.c` refreshes advertised servers
from the type 68 dump on lookup, even after `netd -1` exits. It discards
zero lifetimes and ignores stale generated RDNSS lines. Stock musl
consumers read the published list and need the running service for
refresh. Check musl getaddrinfo separately. The native login resolver
is unchanged.

A and AAAA questions share a deadline across connected UDP sockets.
After a positive answer the other question gets up to 200 ms with one
retry at 100 ms. The resolver uses kernel source selection and RFC 6724
scope, deprecation, label, precedence and prefix comparisons with stable
ties. HTTP and HTTPS start another family after 250 ms when the first
connection stalls. For a dual-stack name with retries enabled, SNTP
tries the other family after at most 250 ms of silence. `ip addr` and `ip route` display both families and
accept `-4` or `-6`. The IPv4 route list combines the connected subnet,
the default probe and netd's lease routes. Older kernels can still show
selected IPv6 source addresses. `ip -6 probe ADDRESS PORT` checks a TCP
handshake with a three-second deadline.

## Checks

The hosted tests in `tests/tools/test_net_services.py` exercise the
protocol codecs, simulated clocks and sockets, lease and link changes,
route displays, old and new policy interfaces and guest peer. The
policy test takes OK_TEST_KERNEL_SDK. The desktop models cover the
panel, English and Chinese controls and the authenticated request.
These checks cannot demonstrate real NIC traffic or boot behavior.

For each profile build the network programs and configure xmake with
the matching SDK, toolchain and network manifest as described in
[network services](NET_SERVICES.md). Use `--net_services_supervised=n`
and build `xmake net-services-dhcp-fixture-image`. Set BUILD to the
profile and mode build directory, ROOTFS to the SimpleFS image and
EVIDENCE to a directory in ObfuscationEvidence.

```sh
python3 -B scripts/test_net_services.py --net6 --arch "$ARCH" \
  --qemu "$QEMU" --kernel "$BUILD/fixtures/net-services-dhcp/distro/kernel.bin" \
  --package "$BUILD/fixtures/net-services/package" --rootfs "$ROOTFS" \
  --output "$EVIDENCE/$ARCH/net6"
```

The peer claims 192.0.2.50 during probing. It expects a decline, offers
192.0.2.51 with classless routes, drops T1 and accepts the T2 broadcast.
It answers DNS over IPv6 with malformed, stale and duplicate traffic.
The gate checks both address families, a TCP handshake, an RDNSS
withdrawal and a subsequent lookup through the DHCP server.

Also run the existing DHCP, loss and supervised gates with the matching
fixtures. In a desktop guest try a /64 and a /128, a duplicate address, a
router replacement, a service restart, clearing both fields and a live
Off/On cycle. Check the dumps, DAD traffic and router preference. Test a
privacy request with and without entropy. Check both locales, authorization denial,
saving and reboot, temporary address DAD and rotation, link down/up,
router and DNS expiry, IPv6-only and IPv4-only reachability and a
blackholed first family. On an older kernel verify DHCP without the
probe, absent RDNSS, legacy address display and normal IPv4 traffic.
Keep guest logs and receipts in ObfuscationEvidence.
