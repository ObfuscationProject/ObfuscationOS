# PACE 1.3.11 on ObfuscationOS

The platform selector is `__OBFUSCATIONOS__`. The build undefines the Linux
selectors and PACE rejects a mixed selection. Keep 1.3.11 and apply the
ordered, zero-fuzz series in [port.json](../ports/pace/port.json) to the
unmodified MIT archive. The kernel remains an SDK dependency of the OS.
The toolchain's musl call ABI and ELF OSABI still select the libc services
used by other native applications. Neither selects PACE's backend.

## Status and event queue contract

**Bring-up only.** Automatic selection reports `temporary_epoll`. The
`PACE_TEMPORARY_EPOLL` switch reuses PACE's epoll implementation, including
its eventfd wake and process check. No liburing, emulated completion, or
probe that treats a failed queue as success. Explicit
`PACE_IO_BACKEND=obfuscation` fails with `not_supported`. The proposed
permanent name is `io_backend::obfuscation`. The queue proposal in the
paired kernel's `docs/plans/EVENT_QUEUE.md` describes a copying transport.
There are no published SDK requests yet.

Only ObfuscationOS recognizes `obfuscation` and `temporary_epoll`. On
upstream platforms these settings still raise `invalid_argument`, and
Windows retains its `ConnectEx` diagnostic.

Temporary epoll uses the full output span up to 256 events. The persistent
reactor supplies 256 slots. While the kernel reports in registration order,
all ready entries fit in one wait if there are at most 256, counting the
eventfd when ready. Beyond that, continuously ready earlier registrations
can still starve later ones. Once the kernel rotates the ready list,
repeated waits can serve a stable ready set larger than one batch. The
256-event cap stays in place. Verify rotation separately with a short
output span.

On `epoll_wait` returning `ENOMEM`, the temporary poller sleeps for 1 ms
and returns an empty batch so the reactor can check timers and posted work.
It allows three such waits per poller, then propagates the fourth error.
A successful wait, including a timeout, resets the count. An interrupted
wait still returns an empty batch.

The new `poller_obfuscation.cpp` owns the operation table, dispatches six
socket opcodes and retires a suspended operation through `socket_io::complete`.
Instantiate it with a device wrapper once available. Remove the temporary
factory and switch, build without the epoll translation unit and use the
SDK's control records. The model in `tests/pace/queue_model.cpp` substitutes
only that device boundary. SENDV must suppress SIGPIPE like SEND. The following are requirements for the wrapper
and the kernel designer.

* Open one close-on-exec `/dev/events` per reactor, SETUP then QUERY.
  Refuse inherited use after fork. Use versioned native-endian records
  aligned to eight bytes on every profile. Preserve IDs, labels and time as
  64-bit fields. Zero-extend pointers via uintptr_t and use checked sizes.
  Translate socket flags, address families and ports into the proposed peer
  record. No raw libc structs on the wire. Translate negative OK errors once
  to the local errno, especially on MIPS. Success includes fd 0.
* Use one increasing nonzero ID sequence per queue including WATCH. Match
  cancellation and results by ID. Readiness labels are opaque generation
  tokens, never pointers. WATCH must recheck after linking, report hangup
  and error, and disarm both directions at delivery. Rearm a surviving
  direction. Reject stale events on fd close/reuse. Pipes and externally
  adopted descriptors need this path too.
* ACCEPT delivers a nonblocking close-on-exec fd. CONNECT finishes the
  original handshake. The proposed first slice supports only ACCEPT,
  RECV, SEND and WATCH for TCP. Decline CONNECT before submission and use
  nonblocking connect, WATCH and SO_ERROR until QUERY advertises it.
  SEND suppresses SIGPIPE. RECV returns a short count or
  stream EOF. SENDV preserves the partial cursor across header/body spans.
  SENDTO/RECVFROM preserve sender, copied length, empty datagrams and TRUNC.
  Copy peer and vector metadata at admission. The wrapper updates the
  borrowed message's name, length and flags before completing it.
  V1 lacks ancillary data. Return unsupported **before** admission for
  control messages. UDP's DONTWAIT sends need a single attempt and a chance
  to recheck congestion credit before retry. Decline that mode if the queue
  would park unconditionally.
* A false submit means nothing can still reference the operation. A true
  submit pins the coroutine frame, spans, iovecs, address and control
  storage through exactly one terminal result, even on immediate success.
  No inline resumption. CANCEL decides synchronously and never releases
  storage. Drain success, ECANCELED, timeout and losing cancellation races
  alike. PACE defers close to the last completion and closes a late accepted
  fd on cancellation. SHUTDOWN must still permit draining. A zero-copy send
  needs a final release notification before reuse.
* Start single shot. For MULTI, use a separate owner per subscription.
  MORE results cannot retire a one-shot awaiter. Queue accepted fds in
  order and close unclaimed ones on teardown. Lease receive buffers by key,
  transfer them to the consumer and PROVIDE only after it drops the view.
  Pause before consuming a shot when out of buffers or credits. Reserve the
  terminal slot even then. Drain all shots before the final result.
* Convert the reactor's next timer delay to an absolute monotonic ns ENTER
  deadline, zero for poll and UINT64_MAX for indefinite. Recompute after
  interruption. A wait timeout leaves socket requests live. A separate
  TIMER is optional. KICK must be sticky, thread-safe and independent of
  free submission slots so a concurrent post cannot be lost before sleep.
* Bound both arrays by QUERY and the proposed 64-record maximum. Reserve
  one credit per live or unread final, separate shot and post quotas, and
  keep cancellation possible at saturation. On EAGAIN drain before trying
  admission again. A nonnegative ENTER accepted the entire batch, including
  on INTR, FAULT or AGAIN. Retry collection with zero new submissions.
  Bound per-turn work so timers and posts cannot starve. Require at least
  a read and a write per active stream plus listeners and watches, or
  apply backpressure. The proposal allows eight queues per process with
  summed depth up to 1,024. It starts with depth 128 (1–1,024), 64
  vectors per operation, 16 KiB metadata per batch and 1 MiB per transfer.
  Split larger streams, preserve datagram boundaries and obey lower
  provider limits. Never truncate or silently drop results.

Some PACE fast paths still require WATCH plus a synchronous operation even
on completion platforms. These include interruptible/deferred TCP reads in
TLS and HTTP/1, large HTTP/1 writes, HTTP/2's synchronous pump, PROXY/idle
peeks, graceful close, and UDP batch/control operations. They need explicit
transfer integration or a documented readiness path when the SDK lands.
WebSocket direct I/O already defers to the stream on completion backends.

## Platform audit

The review covered 60 files with platform or compiler conditionals in the
pinned src and include trees. Names below omit common directories and file
suffixes.

| Area and files | Choice |
| --- | --- |
| runtime requirements, platform, io_context header and state, cancellation, io_context_io, inline, profiling, signal | GCC C++20, int fds, POSIX ownership, pipe notifications and monotonic clocks. No Win32 handle path. |
| poller, poller_backend, poller_native, poller_iocp, poller_uring, uring_receive, socket_io | Explicit platform dispatch and POSIX socket arguments. IOCP and uring factories only supply unsupported stubs. |
| file_watch, random_bytes, process_owner | Try musl inotify and getrandom, preserving errors. Fork marker or pid comparison for the temporary poller. |
| net adopt_socket, socket_ops, socket_address, gather_write, net, local | POSIX fcntl, sockaddr_storage, iovec, atomic creation flags and accept4. No Darwin lengths, connectx, BSD peer identity or Linux accept-error extensions. |
| ip_options, tcp_options, original_destination, both relay files | Use only available socket option names. No PF, netfilter original destination or splice. |
| udp, udp_message, udp_batch, udp_route | POSIX datagrams, explicit completion seam and portable batch loops. No Linux headers, netlink, mmsg or uring multishot. |
| dns configuration header and implementation, resolver, dns_encrypted/doh | POSIX configuration, hosts and resolver paths. No Apple frameworks or Windows registry. |
| gateway app/services, http1/http1, http2/http2, websocket | POSIX file descriptors and messages. SSE2 or AArch64 NEON only where the compiler advertises them. HTTP/1 header_scan also has a scalar path. |
| crypto certificates, provider, provider_access, vendor blake2 and blake3 | Packaged roots and OpenSSL 3. No glibc-only calls, Windows or Apple stores. Portable BLAKE3 C, no vector object dependencies. AWS-LC-only BLAKE2 source excluded. |
| proxy chain, gss_context and both GSS implementations | POSIX transports. Optional GSSAPI disabled. |
| quic custom_policies, transport socket, workers, streams, qlog_destinations | Portable UDP and file paths. No Linux receive batching, eBPF reuse steering or Linux-only stream optimizations. |
| webrtc/mdns | Outside the requested modules. No BSD-specific multicast sharing. |

## Kernel comparison for bring-up

Source audit against the supplied kernel-batch3 tree. These are implementation
observations, not guest qualification. In particular a constant in musl does
not establish an implemented option. The relevant kernel paths are
`include/ok/abi/linux_{profile_data,tcp_data,udp_call,desktop}.hpp`,
`include/ok/user/linux_bootstrap.hpp`, `src/user/runtime/{entry,private,net,wait,desktop,vm}.*`,
`src/user/{tcp_transfer,linux_udp_receive_order}.hpp` and
`src/posix/entropy.cpp`. The socket option decoder and both setters are in
`private.hpp`. Check option effects separately from successful readback.

| Request or semantic | Kernel and PACE behavior |
| --- | --- |
| epoll_create1(CLOEXEC), ctl ADD/MOD/DEL, wait/pwait, IN/OUT, ERR/HUP/RDHUP, u64 label | Supported. Persistent reactor uses level triggering. Standalone poller uses ONESHOT. Wake stamp based ET exists but is unused. RDHUP is derived from hangup. Check half-close and rotation with a short result array. EPOLLEXCLUSIVE is validated as a hint only, with no wake-one guarantee. PACE never asks for it. |
| eventfd(0, NONBLOCK + CLOEXEC), 8-byte read/write | Supported. Cross-thread wake is coalescible. EINTR retries, a full counter is already readable. The temporary backend requires successful creation and registration. Kernel ceilings include 16 epolls, 32 eventfds, 1,024 fds per process and up to 1,024 entries per instance. |
| poll/ppoll, select/pselect, timerfd, signalfd | Implemented, including time64 paths. No direct timerfd or signalfd dependency. Reactor computes an epoll timeout from steady_clock, signals use sigaction, sigemptyset, nonblocking pipe and lock-free counters. Signalfd readiness depends on the waiting thread. |
| pipe, fcntl GETFL/SETFL and GETFD/SETFD, read/write, close | Supported, including NONBLOCK and CLOEXEC. Also used for adopted descriptors and signal notifications. Verify wake after close and fd reuse. |
| socket, bind, listen, accept4, accept, connect, getsockname, getpeername, shutdown, close | IPv4 TCP/UDP supported. Atomic SOCK_NONBLOCK and SOCK_CLOEXEC on creation/accept. accept4 ENOSYS retries accept and fcntl. Connect handles EINPROGRESS/EALREADY with writable wait and SO_ERROR. PACE retries EINTR and EAGAIN. Check failure consumption, EOF, queued accept and shutdown on each ABI. |
| SOCK_STREAM, SOCK_DGRAM, IPPROTO_TCP/UDP, SO_TYPE/PROTOCOL/ACCEPTCONN/ERROR | Supported on Internet sockets. Descriptor adoption checks the type and state. AF_UNIX pathname streams use the separate Unix handler. SO_PEERCRED uses the kernel peer record via musl ucred. |
| send, recv, sendmsg, recvmsg, gather iovec, MSG_NOSIGNAL, PEEK, DONTWAIT | TCP accepts these flags in their respective directions, up to 64 vectors, no ancillary sends. Short counts advance the cursor. PEEK is used by PROXY and pool probes. UDP sendto/recvmsg supports plain packets, sender output, MSG_TRUNC and empty datagrams. MSG_CTRUNC is checked but the kernel supplies no control data. |
| sendmmsg/recvmmsg, UDP_SEGMENT/GRO | Missing. Portable PACE batches loop over single datagrams and can return a prefix. Explicit segmentation/coalescing requests fail unsupported. No netlink route MTU query, io_uring, splice relay or reuseport eBPF. Relay copies. sendfile/sendfile64 exist in the file ABI but PACE serves files by openat/read and transport writes. |
| SO_REUSEADDR, SO_KEEPALIVE, TCP_NODELAY | Set/get and inheritance implemented. The stream service stores these booleans. Do not infer Linux bind sharing, keepalive probes or a change to Nagle behavior from success. The kernel uses fixed buffers. |
| socketpair(AF_UNIX, SOCK_DGRAM, 0), local bind/unlink | musl's direct socketpair or socketcall path supports the upstream poller fixture. Check datagram boundaries and fd recycling. File-backed Unix listeners need a writable directory. Peer identity support must be checked on accepted sockets. |
| SO_BROADCAST | Supported as a stored IPv4 UDP boolean in the musl ABI. The IPv4 round-trip test toggles it. PACE rejects IPv6 broadcast before setsockopt. |
| SO_REUSEPORT, SO_REUSEPORT_LB | No sharing/load balancing. Explicit reuse requests fail. Use one listener worker. QUIC group reuse cannot be assumed from the header macro. |
| TCP_FASTOPEN, FASTOPEN_CONNECT, KEEPIDLE, KEEPINTVL, KEEPCNT, USER_TIMEOUT | No corresponding setter. Explicit options throw. Default TCP does not need them. |
| IPV6_V6ONLY, mapped IPv4 and dual-stack | IPv6 types and address codecs exist, but setting V6ONLY is missing. PACE sets it even at socket creation. Expect IPv6 TCP/UDP setup to fail. Use numeric IPv4 for bring-up. |
| IP_PKTINFO/RECVTOS, IPV6_RECVPKTINFO/RECVTCLASS, IP_TOS/IPV6_TCLASS and source cmsgs | Missing. No ECN or destination/interface reporting. Explicit packet_info fails. QUIC retries plain UDP on unsupported/no-protocol-option/ENOSYS. Verify wildcard source selection separately. |
| IP_MTU_DISCOVER, IPV6_MTU_DISCOVER, PMTUDISC_DO/DONT, DONTFRAG | Missing. Requested DF throws. QUIC disables MTU probing on unsupported/no-protocol-option. Native UDP capacity is 1,472 bytes, 16 sockets and a base queue of two packets per socket. Test bursts and loss. |
| SO_BINDTODEVICE, if_indextoname, interface ioctl, SO_MARK and routing table | UDP binding accepts the kernel Ethernet device or unbind, subject to authority. No TCP device setter. Check if_nametoindex and if_indextoname on an actual interface. Address conversion with inet_pton/ntop is local to musl. SO_MARK and SO_SETFIB unavailable. Explicit selection errors propagate. |
| IP_TRANSPARENT, IPV6_TRANSPARENT, RECVORIGDSTADDR, SO_ORIGINAL_DST | No transparent bind or interception support. Explicit options fail, original destination lookup reports unsupported. No fallback to a fabricated address. Multicast membership/interface options in WebRTC are out of scope. |
| getrandom, getentropy, open/read /dev/urandom | Trusted source required. Kernel can report EAGAIN when unavailable. PACE retries interruption and only tries the device on ENOSYS/EPERM. OpenSSL uses its getrandom seed method through musl getentropy, forced into the static link because its reference is weak. No deterministic entropy substitution. |
| getpid, mmap/private anonymous, madvise, munmap, fork | VM implements advice 0 through 4 only. WIPEONFORK fails and process_owner compares pids. Recreate contexts after fork. |
| pthreads, TLS, mutex/condition, futex, clone, sched_yield, affinity | Implemented paths, including timed waits. Kernel has sched_getaffinity/setaffinity. PACE's context affinity checks enforce ownership, they do not pin CPUs. Test remote posts, timeouts, exception handling and worker stack space under load. |
| time, clock_gettime, sleep, filesystem and name service | Realtime and monotonic clocks including time64. open/openat with RDONLY, NONBLOCK, DIRECTORY, NOFOLLOW, CLOEXEC, stat/lstat/fstat, getcwd, read, write, seek, rename, unlink and directory traversal have handlers. Test static file no-follow semantics. PACE reads /etc/hosts and /etc/resolv.conf, otherwise tries 127.0.0.1 DNS unless servers are supplied. This requires an actual resolver. |
| Platform-specific alternatives | SO_NOSIGPIPE is absent. Use MSG_NOSIGNAL. No BSD SO_USER_COOKIE, TCP_CONNECTION_INFO, IP_RECVDSTADDR, IP_SENDSRCADDR, IP_BOUND_IF or IPV6_BOUND_IF path. The SO_BINDTODEVICE branch takes precedence over IP_UNICAST_IF/IPV6_UNICAST_IF. No RAW route socket, Windows extension ioctls, BSD EVFILT or O_EVTONLY. |
| inotify_init1, add_watch, read | No inotify syscall family. IN_NONBLOCK, IN_CLOEXEC, IN_ONLYDIR, modify, attribute, close-write, create/delete, move, unmount, ignored and overflow events cannot be used. Watch construction reports the error. No automatic file reload. Do not substitute a successful inert watch. |

## Portability review

| Site | Finding and checks |
| --- | --- |
| net/address and socket_address, PROXY, DNS wire, HTTP/2, HTTP/3, QPACK and QUIC native/wire | Ports use network order. The protocol readers assemble octets and fields explicitly. Preserve 64-bit QUIC offsets and lengths through validation before indexing a span. Test non-palindromic port, address and varint values on mips, mips64 and ppc. A successful little-endian round trip alone can conceal two matching mistakes. |
| gateway/content_hash, WebSocket, HTTP/1 header scan | The gateway hash reads little-endian lanes explicitly on big-endian targets. Masking repeats the four key bytes in a word and uses memcpy for unaligned scalar loads and stores. SSE2 and NEON paths have scalar tails. Exercise fragmented messages with odd payload offsets and lengths. |
| net/udp_message, socket_address, gather_write | Control storage has control-header alignment. Sender addresses use socket storage. iovec counts, socklen_t, ancillary padding and truncation flags belong to the local ABI. Never cast a packet byte span to a native word pointer or send a musl msghdr across the queue ABI. |
| runtime/signal, gateway/services, TLS ticket and application counters | The signal path statically checks lock-free 32-bit, uintptr_t and size_t operations. Gateway hits and generation, ticket clocks and other 64-bit counters need ordinary thread-safe atomics. mips, ppc and rv32 use the existing locked helpers in ports/python/runtime.c in libpace_runtime.a. They cannot run inside a signal handler. The same file supplies popcount on mips64. Check final symbols and contention under load. |
| gateway/services and runtime timers | Use musl time_t, stat and steady_clock. On rv32 long is 32 bits and time_t is 64 bits. Leave clock syscalls to musl. Pass only a bounded millisecond interval to epoll. Test an HTTP file date beyond 2038 and timer cancellation on rv32. |
| i386 C++ ABI | The current i386-elf compiler uses long and unsigned long for ptrdiff_t and size_t. A C++-only bits/alltypes.h in the hosted libstdc++ build supplies those compiler types before musl, including while building libsupc++. The C ABI and the musl tree remain unchanged. Rebuild every C++ object with these headers. Do not mix this SDK with i686-linux-musl C++ objects. Rebuild on transition to that toolchain. |

### PACE bug independent of the OS

In 1.3.11, src/quic/core/streams.cpp narrows the available send credit to
size_t before taking the smaller of credit and span length. On ILP32,
exactly 4 GiB becomes zero even with a nonempty first span. Patch 0005
caps the credit at SIZE_MAX while still in uint64_t. The hosted test runs
the original and patched span calculations with a 32-bit bound and two
nine-byte spans. It expects zero progress before and 18 bytes afterwards.
The i386 type mismatch, missing kernel options and pending queue are
separate integration issues.

## Offline build

Use the shared musl 1.2.5 build and hosted libstdc++ 14.2.0 build for the
same profile, mode and compiler. See [the C++ recipe](qualification/HOSTED_LIBSTDCXX.md).
Use a fresh libstdc++ build for i386. Retain the GCC source notices in
its work directory. Supply both manifest digests from the corresponding
builds. This recipe uses the static startup objects, libc.a and the
profile's compiler runtime. No target executable runs during packaging.

```sh
python3 -B tools/build_pace.py --arch x86_64 --mode debug \
    --shared-build "$MUSL" --shared-manifest-sha256 "$MUSL_SHA" \
    --libstdcxx-build "$CXX" --libstdcxx-manifest-sha256 "$CXX_SHA" \
    --archives "$STORE" --archives "$STORE/pace" --archives "$ARCHIVES" \
    --jobs 2 --out "$OUT"
```

Use a tracked checkout or exported tree as required by the ports inventory.
Repeat for i386, x86_64, aarch64, arm32, rv64, rv32, loongarch64, mips,
mips64 and ppc. The repeatable archive directories contain the pinned
PACE, zlib, OpenSSL, cacert, tomlplusplus and doctest inputs. The first
matching filename must have the pinned digest. GCC and musl archive
identities are checked in the admitted builds. Use host Perl, make, patch,
Python with lzma and the toolchain used for the sysroot. OpenSSL 3.5.7
uses the portable C implementation on all profiles, with 32/64-bit
configuration, pthreads and getrandom. No assembly, DSO, shared libraries,
engines, async stack switching or external providers. PACE uses OpenSSL
primitives for its own TLS and QUIC protocols.

The manifest records commands, inputs, ELF metadata and the package
producer. `packages/pace-1.3.11.okpkg` installs under
`/var/pkg/store/pace/cur/files`. Run `paced --features` or
`paced check -c /var/pkg/store/pace/cur/files/share/pace/static.toml`.
The sample is a single-worker IPv4 static site. `pace-get URL` prints
a successful response body. Without a URL it serves and fetches a chunked
HTTP/1.1 response with a trailer over loopback. Both modes flush stdout
and return a nonzero status if writing the body fails. `paced` and
`pace-get` share one static binary to fit the store payload limit.

For development run `base64 -d share/pace/sdk.tar.xz.b64 | tar -xJ`
from an extracted package on the build host. Before compression the builder
checks each SDK file for paths to the checkout, output, archive directories,
musl and libstdc++ builds and toolchain. It uses Base64 to avoid accidental
drive paths in the store's byte audit. It also writes `OUT/sdk.tar.xz`.
The unpacked SDK is also in `OUT/sdk`. Use the same ABI flags, musl and
libstdc++ headers as the builder, plus `@SDK/pace.flags -I SDK/include`.
Link the needed `SDK/lib/libpace_*.a`, libssl.a, libcrypto.a, libz.a,
the matching libstdc++.a, compiler runtime and libc.a in a linker group.
Keep the builder's startup objects, `-Wl,-u,getentropy`, ELF marking and
profile-specific link flags. The static link command in the manifest
shows the exact order. The SDK does not contain the compiler or sysroot.
Keep the package installed for the trust store. PACE reads only
`ssl/cert.pem` under the package root, independent of SSL_CERT_FILE.
A missing or empty store is an error.

## Checks and handoff

```sh
PACE_ARCHIVES="$STORE:$STORE/pace:$ARCHIVES" python3 -B tests/tools/test_build_pace.py
python3 -B scripts/test_store_package.py --arch x86_64 --qemu "$QEMU" \
    --kernel "$KERNEL" --rootfs "$ROOTFS" --packages-build "$PACKAGES" \
    --package "$OUT/packages/pace-1.3.11.okpkg" --out "$EVIDENCE"
```

The hosted tests also run without archives, skipping the source test.
With archives, the source test checks upstream platform branches. On Linux
it also exercises the client's output code against a full device and a
closed pipe. The hosted reactor uses seven local socket pairs and a wrapped
`epoll_wait` that returns ready readers in registration order. It also
injects transient and persistent memory failures.

On a compatible x86_64 host run `OUT/checks/queue-model` separately.
It drives real PACE coroutine suspension, a declined request, short send,
gather writes, watch removal, 64-bit IDs and cancellation through a fake device. This gives no evidence
of a working kernel queue.

Use the [store test prerequisites](STORE.md) and keep the build's
`checks` and manifest beside `packages`. Only the disposable guest disk
gets the doctest binary and the upstream localhost fixtures. The TLS test
loads the packaged roots first, then adds the test CA in memory to that
one client. The public test key never enters the store. Set the guest
clock within the fixture validity period (2020–2040) and provide trusted
entropy. The suite checks gateway configuration, HTTP, selected upstream
reactor, address, TCP rearming, accept and read cancellation, UDP tests,
fragmented WebSocket echo, verified TLS and 100 separate TCP echo
connections in ten batches of ten. The
128 user stream slots in native_tcp_stream.hpp cannot hold 100 simultaneous
loopback pairs. In `OS reactor fairness`, six TCP readers each have 32 bytes
queued and take one byte per notification. A seventh connection sends
one byte. It must be served before any busy reader takes 16 bytes.
The suite repeats HTTP after reboot, verifies and removes the signed installation.

Still qualify DNS against a real resolver, public-root TLS against a
trusted endpoint, HTTP/2, proxy, QUIC and HTTP/3 against peers, and
resource exhaustion and cancellation races on each profile. Report kernel
failures with the profile, exact call, flags and errno. For the first
queue slice require explicit obfuscation selection, transfer counters
and TCP echo, cancel, EOF and wake tests without temporary epoll.
