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

// Elsewhere, and before the service exists, one line wait admits the top
// half. A refused wait leaves the caller responsible for the final check. So
// does every 16th pass without a signal, as in wait_until(): the device lost
// an interrupt, or this x86_64 board has no I/O APIC and its lines stay out of
// the spin service's reach.
// Shutdown retires the platform lines before the last storage barriers: a
// binding made earlier then delivers nothing, and the caller has to poll.
inline bool service_block_irqs(ok::interrupt::DeviceBinding& binding, const DeviceSignal& signal)
{
    ok::smp::serve_while_spinning();
    if (!ok::interrupt::platform_irqs_started())
    {
        return false;
    }
    static_cast<void>(ok::interrupt::drain_platform_irqs());
    if (signal.pending())
    {
        return true;
    }
    if (!spin_takes_lines || !ok::smp::spin_service)
    {
        ok::interrupt::DeviceCompletion wake{binding};
        if (signal.pending())
        {
            return true;
        }
        if (!wake.wait())
        {
            return false;
        }
    }
    return signal.pending()
           || block_passes.fetch_add(1, std::memory_order_relaxed) % silent_passes != silent_passes - 1;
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
