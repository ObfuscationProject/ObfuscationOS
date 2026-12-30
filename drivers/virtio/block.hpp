#pragma once

#include <ok/core/module_services.hpp>
#include <ok/driver/driver.hpp>
#include "poll.hpp"

namespace os::drivers
{

// Discover and initialize one QEMU Virtio disk without changing disk contents.
// The returned device has static lifetime. A missing transport returns not_found.
// The original attempt is one-shot; failed queue ownership is never reconstructed.
ok::Result<ok::driver::BlockDevice*> probe_virtio_block(const ok::NativeModuleContext* context = nullptr);
ok::Result<ok::driver::BlockDevice*> probe_installation_peer();

// Only the drained check requires an idle queue.
// This neither stops producers nor releases the device's DMA storage.
ok::Status capability_virtio_block_shutdown(const ok::driver::BlockDevice& device);
ok::Status preflight_virtio_block_shutdown(const ok::driver::BlockDevice& device);

// Called only after the original mounted provider has sealed clean. Closes
// request admission and checks reset acknowledgment; queue storage stays pinned.
ok::Status stop_virtio_block_shutdown(const ok::driver::BlockDevice& device);

ok::Status abort_virtio_block_probe();
} // namespace os::drivers

namespace os::drivers::detail
{
using ok::driver::BlockLimits;
using ok::driver::BlockTransfer;
using Kind = BlockTransfer::Kind;

inline ok::Status validate_transfer(BlockTransfer request, BlockLimits limits, ok::driver::BlockGeometry disk)
{
    if (request.fua && (!limits.fua || request.kind != Kind::write))
    {
        return ok::Status::unsupported("unsupported block FUA");
    }
    if (request.kind != Kind::read && !disk.writable)
    {
        return ok::Status::denied("read-only disk");
    }
    if (request.kind == Kind::flush)
    {
        return request.in.empty() && request.out.empty() ? ok::Status{} : ok::Status::invalid_argument("flush payload");
    }
    const bool read = request.kind == Kind::read;
    const auto bytes = read ? request.out.size() : request.in.size();
    if ((!read && request.kind != Kind::write) || !(read ? request.in.empty() : request.out.empty()) || !bytes
        || bytes > limits.bytes || bytes % 512 || request.first_block >= disk.block_count
        || bytes / 512 > disk.block_count - request.first_block)
    {
        return ok::Status::invalid_argument("invalid block transfer");
    }
    return {};
}

// Profiles whose device lines reach every CPU. The spin service, which the
// kernel sets on all profiles, takes a pending line only on these.
#if defined(__x86_64__) || defined(__aarch64__) || (defined(__riscv) && __riscv_xlen == 64)
inline constexpr bool spin_takes_lines = true;
#else
inline constexpr bool spin_takes_lines = false;
#endif
inline constexpr ok::u32 silent_passes = 16;
inline constinit std::atomic<ok::u32> block_passes{};

// The fast path only drains. NVMe can run it without the binding gate.
inline bool drain_block_irqs()
{
    ok::smp::serve_while_spinning();
    if (!ok::interrupt::platform_irqs_started())
    {
        return false;
    }
    static_cast<void>(ok::interrupt::drain_platform_irqs());
    return true;
}

inline bool check_block_signal(const DeviceSignal& signal)
{
    // A lost interrupt or an 8259 outside the spin service still needs a hardware check.
    // Two CPUs may count one pass: that only moves the check. The i386 has no atomic addition.
    if (signal.pending())
    {
        return true;
    }
    const auto pass = block_passes.load(std::memory_order_relaxed);
    block_passes.store(pass + 1, std::memory_order_relaxed);
    return pass % silent_passes != silent_passes - 1;
}

// Under the binding gate. The SDK samples the line event before the final
// probe and checks the sample again with interrupts masked at halt admission.
template <class Ready>
bool service_block_irqs(ok::interrupt::DeviceBinding& binding, const DeviceSignal& signal, Ready ready)
{
    if (!drain_block_irqs())
    {
        return false;
    }
    if (!spin_takes_lines || !ok::smp::spin_service)
    {
        ok::interrupt::DeviceCompletion wake{binding};
        if (signal.pending() || ready())
        {
            return true;
        }
        if (!wake.wait())
        {
            return false;
        }
    }
    return check_block_signal(signal);
}

inline bool service_block_irqs(ok::interrupt::DeviceBinding& binding, const DeviceSignal& signal)
{
    return service_block_irqs(binding, signal, [] { return false; });
}

// A slot stays reserved after hardware completion until its owner takes the result.
struct BlockSlot
{
    BlockTransfer request{};
    ok::u64 tag{}, started{};
    PollLimit clock{};
    ok::Status result{};
    bool pending{};

    void begin(ok::u64 id, BlockTransfer transfer, ok::u64 now)
    {
        tag = id;
        request = transfer;
        started = now;
        clock = {now};
        result = {};
        pending = true;
    }

    bool expired(ok::Result<ok::u64> now)
    {
        return !now || clock.expired(now.value()) || now.value() - started >= request_deadline_ns;
    }

    void finish(ok::Status status = {})
    {
        result = status;
        pending = false;
    }

    ok::Result<bool> take(const void* data)
    {
        if (pending)
        {
            return false;
        }
        if (result && request.kind == Kind::read)
        {
            __builtin_memcpy(request.out.data(), data, request.out.size());
        }
        tag = 0;
        request = {};
        if (!result)
        {
            return result;
        }
        return true;
    }
};
} // namespace os::drivers::detail
