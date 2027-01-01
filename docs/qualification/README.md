# Qualification notes

Per-slice qualification notes for ObfuscationOS. Each file records one bounded
implementation slice, its exact scope, its tests and its limits at the time it was
qualified. They are historical records. See the [system map](../ARCHITECTURE.md)
for current behavior, the [index](../README.md) for individual guides
and the [generated matrix](../plans/STATUS.md) for ledger entries.
Execution receipts live in the
separate ObfuscationEvidence repository.

## Using an old test recipe

The current [validator](../../tools/kernel_sdk.py) requires module ABI 108
on all ten profiles. A number in a dated note describes the inputs for
that run. A passing result there does not qualify a different SDK.

Several retained guest tools cannot produce a current result. These
restrictions do not apply to the whole OS or to offline parser tests.

| Tools | What the code checks |
| --- | --- |
| [Signal sleep](../../tools/native_signal_sleep_evidence.py) and the child, signal, pipe, futex and poll probes importing its `admit_sdk` | The shared validator requires 108. A second check requires 31. No export satisfies both. |
| Pthread smoke, robust lists, signal masks, signal delivery and ordinary signal qualification | [Common admission](../../tools/object_pressure_evidence.py) requires 108. The individual checks still require 31. |
| [Linux stat runner](../../tools/build_linux_stat_runner.py), `test_linux_stat_user.py` and the journalled mode and directory mode builders in `tools/` | The scripts check for 31 in addition to using the shared validator. |
| [Journalled root fixture](../../tools/test_journalled_root.py) | Its extra ABI check requires 34. See [storage](../STORAGE.md) for the current production writer. |
| [Raw threads](../../tools/qualify_native_threads.py) and [MIPS64 arithmetic](../../tools/qualify_mips64_softfp.py) | The common check requires 108 but the scripts still write `sdk_abi=31` in their records. |

Keep the original tool and SDK versions with each historical result.
Do not change a receipt or relax SDK checks to reproduce it.

## Notes

| File | Subject |
| --- | --- |
| [APPKIT.md](APPKIT.md) | AppKit 1 hosted checks |
| [APP_SDK.md](APP_SDK.md) | Application SDK walkthrough and obstacles |
| [astra-net6os.md](astra-net6os.md) | Network services and Settings |
| [AUDIO_PLAYBACK.md](AUDIO_PLAYBACK.md) | Virtio playback |
| [CLOCK_DRIFT.md](CLOCK_DRIFT.md) | Guest clock drift against the host |
| [COMPOSITOR.md](COMPOSITOR.md) | Compositor qualification (WT3.2) |
| [DESKTOP_APP_FAULTS.md](DESKTOP_APP_FAULTS.md) | Desktop file operations at integration |
| [DESKTOP_APPS.md](DESKTOP_APPS.md) | Desktop applications qualification (WT3.3) |
| [DESKTOP_AUDIO.md](DESKTOP_AUDIO.md) | Desktop playback |
| [DESKTOP_IDLE.md](DESKTOP_IDLE.md) | Desktop idle work in the hosted models |
| [DESKTOP_SESSION.md](DESKTOP_SESSION.md) | The desktop session from power on to shut down, on ten profiles |
| [GETTY_LOGIN.md](GETTY_LOGIN.md) | getty and login on a PTY (WT2.2 feat/getty-login) |
| [HOSTED_LIBSTDCXX.md](HOSTED_LIBSTDCXX.md) | Hosted libstdc++ over dynamic musl: C++ programs in the guest on nine profiles |
| [INTERACTIVE_TOOLS.md](INTERACTIVE_TOOLS.md) | Interactive shell and editor |
| [JOURNALLED_BOOTSTRAP_METADATA.md](JOURNALLED_BOOTSTRAP_METADATA.md) | Journalled bootstrap metadata |
| [KERNEL_SDK31.md](KERNEL_SDK31.md) | Kernel SDK31 consumer boundary |
| [KERNEL_SDK32_INIT.md](KERNEL_SDK32_INIT.md) | Kernel SDK32 designated init contract |
| [KERNEL_SDK33_INIT.md](KERNEL_SDK33_INIT.md) | Kernel SDK33 designated init contract |
| [KERNEL_SDK65_DRAFT.md](KERNEL_SDK65_DRAFT.md) | Private Kernel SDK ABI65 source contract draft |
| [LINUX_PERSONALITY_GATE.md](LINUX_PERSONALITY_GATE.md) | musl/BusyBox gate on the lifted kernel limits |
| [LINUX_STAT.md](LINUX_STAT.md) | Linux stat user qualification |
| [LINUX_TIMERS.md](LINUX_TIMERS.md) | Linux interval timers on the guest |
| [MIPS64_COMPILER_RUNTIME.md](MIPS64_COMPILER_RUNTIME.md) | MIPS64 binary128 user compiler runtime |
| [MUSL_USERLAND.md](MUSL_USERLAND.md) | Static musl userland ports, driver and rootfs profiles |
| [native-signal-production.md](native-signal-production.md) | Ordinary signal qualification |
| [NATIVE_CHILD_EXIT_GUEST.md](NATIVE_CHILD_EXIT_GUEST.md) | Private child-exit userland probe |
| [NATIVE_CHILD_EXIT_LINEAGE_GUEST.md](NATIVE_CHILD_EXIT_LINEAGE_GUEST.md) | Private child-exit lineage probe |
| [NATIVE_CHILD_EXIT_PRESSURE_GUEST.md](NATIVE_CHILD_EXIT_PRESSURE_GUEST.md) | Private native child-exit pressure guest |
| [NATIVE_CHILD_EXIT_PRESSURE_QUALIFICATION.md](NATIVE_CHILD_EXIT_PRESSURE_QUALIFICATION.md) | Private SDK31 child-exit pressure qualification |
| [NATIVE_CHILD_LIFECYCLE_CONSUMERS.md](NATIVE_CHILD_LIFECYCLE_CONSUMERS.md) | Child lifecycle diagnostics in inherited signal collectors |
| [NATIVE_CHILD_WAIT_SIGNALS.md](NATIVE_CHILD_WAIT_SIGNALS.md) | Private child wait qualification |
| [NATIVE_DESKTOP.md](NATIVE_DESKTOP.md) | Native desktop window handling |
| [NATIVE_FUTEX_SIGNALS.md](NATIVE_FUTEX_SIGNALS.md) | Native FUTEX_WAIT signal fixture |
| [NATIVE_JOURNALLED_DIRECTORY_MODE.md](NATIVE_JOURNALLED_DIRECTORY_MODE.md) | Ordinary-directory journalled chmod |
| [NATIVE_JOURNALLED_DIRECTORY_RECOVERY.md](NATIVE_JOURNALLED_DIRECTORY_RECOVERY.md) | Ordinary-directory chmod cuts and native recovery |
| [NATIVE_JOURNALLED_MODE.md](NATIVE_JOURNALLED_MODE.md) | Checked chmod on a maintained journal mount |
| [NATIVE_JOURNALLED_RECOVERY.md](NATIVE_JOURNALLED_RECOVERY.md) | Native journalled chmod recovery fixtures |
| [NATIVE_JOURNALLED_ROOT.md](NATIVE_JOURNALLED_ROOT.md) | Bounded journalled disk root fixture |
| [NATIVE_LOGGING.md](NATIVE_LOGGING.md) | Bounded native persistent logging |
| [NATIVE_MOUNT_INVENTORY.md](NATIVE_MOUNT_INVENTORY.md) | Native mount inventory |
| [NATIVE_PIPE_BLOCKING_WRITES.md](NATIVE_PIPE_BLOCKING_WRITES.md) | Complete blocking pipe writes |
| [NATIVE_PIPE_IO_DIAGNOSTICS.md](NATIVE_PIPE_IO_DIAGNOSTICS.md) | Composed pipe diagnostics |
| [NATIVE_PIPE_READ.md](NATIVE_PIPE_READ.md) | Owned scalar pipe read qualification |
| [NATIVE_PIPE_SIGNALS.md](NATIVE_PIPE_SIGNALS.md) | Private native pipe signal qualification |
| [NATIVE_PIPE_SIGPIPE.md](NATIVE_PIPE_SIGPIPE.md) | Private automatic SIGPIPE guest |
| [NATIVE_PIPE_VECTOR_PROBE.md](NATIVE_PIPE_VECTOR_PROBE.md) | Private native pipe vector probe |
| [NATIVE_PIPE_WRITE_PROBE.md](NATIVE_PIPE_WRITE_PROBE.md) | Private scalar pipe write probe |
| [NATIVE_POLL_MASK_EXEC.md](NATIVE_POLL_MASK_EXEC.md) | Temporary signal masks across exec |
| [NATIVE_POLL_SIGNALS.md](NATIVE_POLL_SIGNALS.md) | Copied poll/select signal fixture |
| [NATIVE_POLL_TEMPORARY_MASKS.md](NATIVE_POLL_TEMPORARY_MASKS.md) | Private ppoll/pselect temporary-mask execution probe |
| [NATIVE_PROCESS_SIGNALS.md](NATIVE_PROCESS_SIGNALS.md) | Native positive-target process signals |
| [NATIVE_PTHREAD_SMOKE.md](NATIVE_PTHREAD_SMOKE.md) | Bounded ordinary musl pthread execution |
| [NATIVE_RESOLVER.md](NATIVE_RESOLVER.md) | Native local resolver |
| [NATIVE_ROBUST_LISTS_PROBE.md](NATIVE_ROBUST_LISTS_PROBE.md) | Native robust-list probe |
| [NATIVE_SIGNAL_DELIVERY_X86_64.md](NATIVE_SIGNAL_DELIVERY_X86_64.md) | Private x86_64 caught-signal execution fixture |
| [NATIVE_SIGNAL_MASKS_PROBE.md](NATIVE_SIGNAL_MASKS_PROBE.md) | Native signal-mask probe |
| [NATIVE_SIGNAL_PROFILE.md](NATIVE_SIGNAL_PROFILE.md) | Ordinary bounded signal SDK capability |
| [NATIVE_SIGNAL_SLEEP.md](NATIVE_SIGNAL_SLEEP.md) | Private native signal interruption of sleep |
| [NATIVE_SIGNAL_WAIT_GUEST.md](NATIVE_SIGNAL_WAIT_GUEST.md) | Private synchronous signal wait guest |
| [NATIVE_THREADS_PROBE.md](NATIVE_THREADS_PROBE.md) | Raw thread execution probe |
| [NATIVE_ZERO_TRUNCATE.md](NATIVE_ZERO_TRUNCATE.md) | Linked-file zero-truncate user fixture |
| [NET_PROBE.md](NET_PROBE.md) | Kernel link probe and the socketcall fixture |
| [NET_SERVICES.md](NET_SERVICES.md) | netd, resolver, sntp, ip, fetch and the HTTP gate |
| [NOTES_SAVE.md](NOTES_SAVE.md) | Default Notes save behavior |
| [OBJECT_PRESSURE.md](OBJECT_PRESSURE.md) | Actual userland object-pressure qualification |
| [PACKAGES.md](PACKAGES.md) | Packages, installer and rollback |
| [PC_DEVICES.md](PC_DEVICES.md) | PC devices |
| [SERVICES_COMPLETE.md](SERVICES_COMPLETE.md) | Services complete (WT3.5) |
| [SHARED_MUSL_BUILD.md](SHARED_MUSL_BUILD.md) | Shared musl build artifacts |
| [SHARED_MUSL_LOADER.md](SHARED_MUSL_LOADER.md) | Dynamic musl in the guest: ld.so, dlopen, TLS, cancellation on ten profiles |
| [SMP_STRESS.md](SMP_STRESS.md) | Concurrent stress on several vCPUs |
| [STATIC_IPV4_UDP.md](STATIC_IPV4_UDP.md) | Static ARP/IPv4/UDP service |
| [VIRTIO_INPUT_QUEUE.md](VIRTIO_INPUT_QUEUE.md) | virtio-input event queue (`fix/virtio-input-queue`) |
| [WIRED_NICS.md](WIRED_NICS.md) | PCI Ethernet on Astra 4 |
