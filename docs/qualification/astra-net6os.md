# Astra 4 network services and Settings

The distribution consumes a matching exported SDK. Module ABI 107 alone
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
Restart after changing IPv6 mode or privacy. Auto and On both enable
the kernel's SLAAC and DAD. Off disables IPv6 on the Ethernet interface
at boot and excludes IPv6 DNS servers from the generated list immediately.
The temporary IID hook is optional in the SDK. When enabled, the boot
entropy driver supplies up to 32 random identifiers so the network
callback never waits for the device. Without entropy or after exhaustion
the callback defers further generation. Stable addresses remain available.

**Kernel limit.** The paired kernel only accepts IPv4 address and route
changes. Its IPv6 route socket supports dumps. Manual IPv6 address and
router values are validated and saved for editing. Settings explains
the limitation and netd reports `manual6 unsupported`. Neither value
is shown as active based on the saved file. IPv6 DNS works independently.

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

Netd samples the carrier once per second, so a shorter interruption can
pass unseen. When the cable is back it asks for the held address again
(RFC 2131 INIT-REBOOT). A refusal, or no answer to `dhcp-attempts`
requests, starts a new acquisition at once. Without a lease the DHCP
retry follows at once instead of after its pause. The kernel solicits
routers itself; IPv6 routes, name servers and preferred addresses that no
router repeats within 15 seconds go away. This needs a driver that reports
its carrier: the wired drivers and virtio-net do.

Netd checks the link and IPv6 snapshots about once per second and only
rewrites changed files. It interleaves DHCP and advertised recursive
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
fixtures. In a desktop guest check both locales, authorization denial,
saving and reboot, temporary address DAD and rotation, link down/up,
router and DNS expiry, IPv6-only and IPv4-only reachability and a
blackholed first family. On an older kernel verify DHCP without the
probe, absent RDNSS, legacy address display and normal IPv4 traffic.
Keep guest logs and receipts in ObfuscationEvidence.
