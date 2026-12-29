# Native Virtio network device boundary

The external OS driver in `drivers/virtio/net.cpp` supports a single modern
Virtio net device on coherent QEMU RAM. A statically selected transport handles
MMIO on aarch64, arm32, rv64 and rv32, or PCI on i386, x86_64, loongarch64,
mips, mips64 and ppc. The Ethernet queue, DMA ownership ledger, frame bounds,
restart and error retirement logic is shared without a runtime virtual
interface.

The desktop network service configures one interface, `eth0`. The
optional [wired PCI drivers](qualification/WIRED_NICS.md) are disabled
by default. Adding a second card does not provide a second managed link.
See [network settings](qualification/astra-net6os.md) for persistent
configuration and the difference between carrier and address state.

PCI discovery scans bus zero, slots 0–31 and functions 0–7 through the kernel's
serialized configuration service. The driver
requires a Virtio net ID, an explicit mapped memory BAR window, valid and
nonoverlapping modern common, notify, ISR and net-device capabilities, and a
bounded queue notification offset. It rejects legacy-only devices. If BAR
placement or capability validation fails, discovery restores the original
BARs and command and clears tentative mappings before returning. Both
transports require VERSION_1 and a stable MAC, negotiate no checksum or
segmentation offloads, and use two eight-entry split rings. VIRTIO_NET_F_STATUS
is optional: with it the driver reads the link state after a configuration
interrupt, or on every poll without a line, and reports it as the carrier.
Without it the link counts as up. Once the kernel's
interrupt service runs, the kernel network service gate protects start
and delayed attachment of the typed transmit binding
(`virtio_mmio_line`, `pci_intx_line`), clears `VIRTQ_AVAIL_F_NO_INTERRUPT`
and the PCI INTx disable bit (again after a restart, whose rediscovery sets
the INTx disable bit and whose queue setup sets the no-interrupt flags),
and posts the kernel's network event source once for frames used before.
A shared line can fire during binding. The driver publishes the binding
after `drive_events` returns, so the bottom half only calls `post_event`
after the kernel has enabled accounting for the source. The initial post
covers early completions. The kernel owns the counters and must synchronize
posts from multiple CPUs, including reposts by the receive loop. The
bottom half then reads the ISR and, when the device had raised its interrupt,
signals a waiting transmit and posts the source, so the kernel reads the RX
queue and the TX ledger. Without a line or with `virtio_polling`, the
caller polls. A refused sleep switches only that transmit completion to
polling against its original deadline. The binding retains ISR ownership.
A refused IRQ attachment is retried by the next ordinary poll under
the network gate. Stop removes the binding before resetting the device.
A reset must acknowledge DMA quiescence before static queue storage is reused.

PREPARE checks ownership and health with TX in flight. COMMIT reaps
validated TX completions under the device lock, at most one ring per
sample. Between samples the kernel can use the returned credits to
submit previously accepted frames in order. The last of at most 65536
samples is reserved for accounting. Dropped software frames and
unconfirmed submissions count as abandoned. Final preflight validates
late completions on a copy of the ledger. A healthy NIC may still own
descriptors until reset. After reset acknowledgement, stop checks the
retained used ring against a fresh ledger copy before clearing the queues.
Valid late completions leave the COMMIT count unchanged. A device fault,
invalid completion or missing
reset acknowledgement prevents a clean storage seal. For a stalled backend,
the halt harness requires the durable seal followed by a positive
`abandoned_frames` count with `abandoned_stages=0`, then `clean=1 action=halt`.
This applies to both open-close and send-close workloads.

A synchronous `transmit()` waits up to 120 s (`detail::request_deadline_ns`)
for its completion; resets keep a 2 s register poll. QEMU completes a transmit
only when the host network backend has taken the frame, and the guest's
monotonic clock, host time under TCG, keeps running through a host stall, so
the former 2 s completion deadline measured the host, not the device. A missed
deadline returns `fault` but no longer retires the link: the TX ledger still
owns the descriptor and its copied frame, a later `poll_transmit()` reaps a
late completion as it does on the kernel's asynchronous path, and a device
that has stopped only fills the queue, which then refuses admission with
`would_block`. An invalid completion or a device that needs reset still
retires the link until a reset.

`xmake virtio-net-test` invokes the SDK-only probe for any of the ten retained
profiles. It requires an explicit architecture/mode Kernel SDK and matching
cross compiler. The native scenario uses QEMU's framed socket backend with a
separate local peer. The peer compares all 96 transmitted frames byte for byte,
returns their Ethernet replies, and the guest verifies the received frames.
The other scenarios require absence to report not-found and a legacy-only
device to report unsupported. Receipts record SDK, tool, source, image and
serial hashes, external captures and actual execution status. A compile-only
switch makes no execution claim. The older `virtio-net-mmio-test` entry point
remains available for the four MMIO profiles.

The driver exposes raw Ethernet. The kernel owns the UDP stack and
network event accounting. Hosted tests do not qualify physical hardware,
noncoherent DMA or SMP guest execution.
