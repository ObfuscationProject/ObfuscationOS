# PACE 1.3.11 on ObfuscationOS

The platform selector is `__OBFUSCATIONOS__`. The build undefines the Linux
selectors and PACE rejects a mixed selection. Keep 1.3.11 and apply the
ordered, zero-fuzz series in [port.json](../ports/pace/port.json) to the
unmodified MIT archive. The kernel remains an SDK dependency of the OS.
The toolchain's musl call ABI and ELF OSABI still select the libc services
used by other native applications. Neither selects PACE's backend.

## The event queue backend

PACE runs on the event queues of `/dev/events`, natively and without epoll.
Automatic selection reports `obfuscation`, the only backend of this platform.
Any other explicit choice fails with `not_supported`. Upstream platforms do not
know the name and still raise `invalid_argument` for it. The kernel's
`docs/modules/event-queue.md` describes the queue.

| File | Contents |
| --- | --- |
| `lib/eq/eq.h` (this repository) | The queue's calls for C and C++, okcrt and musl |
| `src/runtime/event_queue.hpp` (patch 0003) | One queue: staging, watches, waiting, ids |
| `src/runtime/poller_obfuscation.cpp` (patch 0003) | PACE's poller on it: socket operations and their completion |

* **One queue per reactor**, close-on-exec, depth 512. A fork child does not
  inherit it. The poller refuses the inherited context there and closes nothing.
* **Staging.** Submissions and watches collect in memory and go out with the
  next wait, up to 64 per call. A full queue sends what fits and the rest after
  the next answers. A withdrawn entry that never went out is completed with
  `ECANCELED` by the next wait, like any other.
* **Ids** come from one increasing sequence. The low bit marks watches. A
  watch's answer is accepted only if its id is still the current one of its
  descriptor, so results of a closed, reused or rearmed descriptor are dropped.
* **Transfers.** TCP accept, receive without flags and send with
  `MSG_NOSIGNAL` go through the queue. Connect, vectored sends, datagrams and
  peeks are declined before submission and use a one-shot watch and the
  ordinary call. A stream the queue has no transfers for, such as a UNIX
  socket, answers `EOPNOTSUPP` once. Its descriptor uses watches until PACE
  forgets it.
* **Cancellation** never releases an operation. Its one answer does, whether
  that is `ECANCELED` or the bytes that moved first. The reactor cancels
  operations one by one and drains them, so `EQ_SHUTDOWN` is not used and a
  context can run again.
* **Wake.** Posts from other threads use `EQ_KICK`, which is remembered until
  the reactor waits and needs no room in the queue.
* **Errors** in answers are the kernel's own numbers. `eq_errno` translates
  them once, which matters on MIPS.

The model in `tests/pace/queue_model.cpp` replaces only the queue class.

Some PACE fast paths still require WATCH plus a synchronous operation even
on completion platforms. These include interruptible/deferred TCP reads in
TLS and HTTP/1, large HTTP/1 writes, HTTP/2's synchronous pump, PROXY/idle
peeks, graceful close, and UDP batch/control operations. They need explicit
transfer integration. Until then they use the readiness path.
WebSocket direct I/O already defers to the stream on completion backends.

## Platform audit

The review covered 60 files with platform or compiler conditionals in the
pinned src and include trees. Names below omit common directories and file
suffixes.

| Area and files | Choice |
| --- | --- |
| runtime requirements, platform, io_context header and state, cancellation, io_context_io, inline, profiling, signal | GCC C++20, int fds, POSIX ownership, pipe notifications and monotonic clocks. No Win32 handle path. |
| poller, poller_backend, poller_native, poller_iocp, poller_uring, uring_receive, socket_io | Explicit platform dispatch and POSIX socket arguments. IOCP and uring factories only supply unsupported stubs. |
| file_watch, random_bytes, process_owner | Try musl inotify and getrandom, preserving errors. Fork marker or pid comparison for the poller. |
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
| `/dev/events` SETUP, ENTER, CANCEL, KICK | Supported. ACCEPT, RECV, SEND and WATCH, see above. Check half-close and more ready streams than one array holds. |
| poll/ppoll, select/pselect, timerfd, signalfd | Implemented, including time64 paths. No direct timerfd or signalfd dependency. The reactor computes its wait from steady_clock, signals use sigaction, sigemptyset, nonblocking pipe and lock-free counters. Signalfd readiness depends on the waiting thread. |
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
| gateway/services and runtime timers | Use musl time_t, stat and steady_clock. On rv32 long is 32 bits and time_t is 64 bits. Leave clock syscalls to musl. Pass only a bounded millisecond interval to the poller. Test an HTTP file date beyond 2038 and timer cancellation on rv32. |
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
python3 -B tools/build_pace.py --arch x86_64 --mode debug --kernel-sdk "$SDK" \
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
producer. `packages/pace-1.3.11.oap` installs under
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
    --package "$OUT/packages/pace-1.3.11.oap" --out "$EVIDENCE"
```

The hosted tests also run without archives, skipping the source test.
With archives, the source test checks upstream platform branches. On Linux
it also exercises the client's output code against a full device and a
closed pipe. With `OK_TEST_KERNEL_SDK` naming an exported SDK it also runs the
queue model described below.

On a compatible x86_64 host run `OUT/checks/queue-model` separately.
It drives real PACE coroutine suspension, a declined request, short send,
gather writes, watch removal, a socket without transfers, 64-bit IDs and cancellation through a fake device. This gives no evidence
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
failures with the profile, exact call, flags and errno.
