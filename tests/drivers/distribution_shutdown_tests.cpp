#include <ok/core/extension.hpp>
#include <ok/driver/entropy.hpp>

#include <cassert>
#include <cstdlib>

// Only service boundaries are modeled. The driver calls and phase selection
// below are the boot extension's own.
namespace ok
{
class Kernel
{
public:
    Kernel& gui()
    {
        return *this;
    }

    Kernel& desktop()
    {
        return *this;
    }

    Kernel& compositor()
    {
        return *this;
    }

    Kernel& posix()
    {
        return *this;
    }

    Kernel& console()
    {
        return *this;
    }

    Status write(std::string_view)
    {
        return {};
    }

    usize shared_buffer_count() const
    {
        return buffers;
    }

    usize surface_count() const
    {
        return windows;
    }

    driver::EntropySource* entropy_source() const
    {
        return source;
    }

    void set_entropy_source(driver::EntropySource* value)
    {
        source = value;
    }

    usize buffers{}, windows{};
    driver::EntropySource* source{};
};
} // namespace ok

#include "modules/boot/distribution.cpp"

namespace os::boot
{
Status DistributionRuntime::shutdown_storage_capability(fs::VirtualFileSystem&, SystemPowerAction)
{
    std::abort();
}

Status DistributionRuntime::shutdown_storage_preflight(fs::VirtualFileSystem&, SystemPowerAction)
{
    std::abort();
}

Status DistributionRuntime::shutdown_storage_seal(fs::VirtualFileSystem&, const ShutdownStorageBarrier&)
{
    std::abort();
}

struct MissingStorage : KernelExtension
{
    Status shutdown_capability(Kernel&) override;
    Status shutdown_preflight(Kernel&) override;
    Status shutdown_stop_producers(Kernel&) override;
    Status shutdown_transmit_idle(Kernel&, usize&) override;
    Status shutdown_storage_capability(fs::VirtualFileSystem&, SystemPowerAction) override;
    Status shutdown_storage_preflight(fs::VirtualFileSystem&, SystemPowerAction) override;
};

struct MissingDrain : KernelExtension
{
    Status shutdown_capability(Kernel&) override;
    Status shutdown_preflight(Kernel&) override;
    Status shutdown_stop_producers(Kernel&) override;
    Status shutdown_storage_capability(fs::VirtualFileSystem&, SystemPowerAction) override;
    Status shutdown_storage_preflight(fs::VirtualFileSystem&, SystemPowerAction) override;
    Status shutdown_storage_seal(fs::VirtualFileSystem&, const ShutdownStorageBarrier&) override;
};

struct WrongDrain : MissingDrain
{
    using MissingDrain::shutdown_transmit_idle;
    Status shutdown_transmit_idle(Kernel&, usize);
};

static_assert(!ShutdownExtension<MissingStorage> && !ShutdownExtension<MissingDrain> && !ShutdownExtension<WrongDrain>);
static_assert(ShutdownExtension<DistributionRuntime>);

struct Link final : drivers::EthernetDriver
{
    bool live{};
    unsigned samples{}, submissions{};
    unsigned stops{};
    Status health{}, drain{}, stop_result{};

    Status start() override
    {
        live = true;
        return {};
    }

    Status stop() override
    {
        assert(net::service_gate.owned_by_current_cpu());
        ++stops;
        live = false;
        return stop_result;
    }

    bool active() const override
    {
        return live;
    }

    Status shutdown_capability() const override
    {
        return health;
    }

    Status shutdown_transmit_idle(usize& pending) override
    {
        pending = drain ? 0 : 3;
        ++samples;
        return drain;
    }

    Status shutdown_preflight() const override
    {
        return drain ? health : Status::busy();
    }

    Status transmit(std::span<const std::byte>) override
    {
        std::abort();
    }

    Status try_transmit(std::span<const std::byte>) override
    {
        ++submissions;
        return {};
    }

    void plug(bool up)
    {
        carrier_ = up;
    }

    Result<usize> poll_transmit(usize) override
    {
        return usize{1};
    }

    usize transmit_credit() const override
    {
        return 7;
    }

    Result<usize> receive(std::span<std::byte>) override
    {
        std::abort();
    }

    std::array<u8, 6> mac() const override
    {
        return {};
    }
} nic, other;

Link* current = &nic;

struct Rng final
    : drivers::EntropyDriver
    , driver::EntropySource
{
    unsigned stops{};
    Status idle{}, health{}, reset{};

    Status fill(std::span<std::byte>) override
    {
        std::abort();
    }

    driver::EntropySource& source() override
    {
        return *this;
    }

    Status shutdown_capability() const override
    {
        return health;
    }

    Status preflight_shutdown() const override
    {
        return idle;
    }

    Status stop_shutdown() override
    {
        ++stops;
        return reset;
    }
} rng, stranger;

Rng* entropy = &rng;
Status inventory{};

unsigned playback_stops;

void stop_unused_playback()
{
    ++playback_stops;
}

Status shutdown_driver_inventory()
{
    return inventory;
}

drivers::EthernetDriver* ethernet_driver()
{
    return current;
}

Result<drivers::EthernetDriver*> acquire_ethernet_driver()
{
    return current;
}

drivers::EntropyDriver* entropy_driver()
{
    return entropy;
}
} // namespace os::boot

int main()
{
    using namespace os::boot;
    usize pending{42};
    Kernel kernel;
    DistributionRuntime runtime;
    assert(runtime.self_test(kernel));
    assert(!runtime.shutdown_capability(kernel));
    Kernel wrong;
    entropy = nullptr;
    assert(runtime.shutdown_capability(kernel) && runtime.shutdown_preflight(kernel));
    assert(!runtime.shutdown_capability(wrong) && !runtime.shutdown_preflight(wrong));
    assert(!runtime.shutdown_transmit_idle(kernel, pending) && !nic.samples && !pending);
    kernel.source = &stranger;
    assert(!runtime.shutdown_capability(kernel) && !runtime.shutdown_preflight(kernel));
    entropy = &rng;
    assert(!runtime.shutdown_capability(kernel));
    kernel.source = &rng;
    inventory = Status::fault();
    assert(!runtime.shutdown_capability(kernel));
    inventory = {};
    assert(runtime.network_link(kernel));
    nic.drain = Status::would_block();
    rng.idle = Status::busy();
    assert(runtime.shutdown_capability(kernel) && !runtime.shutdown_preflight(kernel));
    assert(
        runtime.shutdown_transmit_idle(kernel, pending).code() == StatusCode::would_block && nic.samples == 1
        && pending == 3
    );
    assert(runtime.network_try_transmit(kernel, {}) && nic.submissions == 1);
    auto link = runtime.network_poll_transmit(kernel, 8);
    assert(link && link.value().completed == 1 && link.value().credit == 7 && link.value().carrier);
    nic.plug(false);
    assert(!runtime.network_poll_transmit(kernel, 8).value().carrier);
    nic.drain = Status::fault();
    assert(runtime.shutdown_transmit_idle(kernel, pending).code() == StatusCode::fault && pending == 3);
    current = &other;
    other.live = true;
    assert(!runtime.shutdown_transmit_idle(kernel, pending) && !runtime.shutdown_capability(kernel));
    assert(!runtime.network_try_transmit(kernel, {}) && !other.submissions);
    current = &nic;
    nic.drain = {};
    assert(runtime.shutdown_transmit_idle(kernel, pending) && nic.samples == 3 && !pending);
    nic.live = false;
    assert(runtime.shutdown_capability(kernel) && !runtime.shutdown_preflight(kernel));
    nic.live = true;
    assert(!runtime.shutdown_preflight(kernel));
    rng.idle = {};
    rng.health = Status::fault();
    assert(!runtime.shutdown_capability(kernel));
    rng.health = {};
    kernel.buffers = 1;
    assert(!runtime.shutdown_capability(kernel));
    kernel.buffers = 0;
    kernel.windows = 1;
    assert(!runtime.shutdown_preflight(kernel));
    kernel.windows = 0;
    assert(runtime.shutdown_preflight(kernel) && !rng.stops && !nic.stops && kernel.source);
    nic.stop_result = Status::io_error();
    for (int i = 0; i < 2; ++i)
    {
        assert(runtime.shutdown_stop_producers(kernel).code() == StatusCode::io_error);
    }
    assert(!kernel.source && rng.stops == 1 && nic.stops == 1 && playback_stops == 1);

    DistributionRuntime failed_rng;
    kernel.source = &rng;
    rng.reset = Status::fault();
    assert(failed_rng.self_test(kernel) && failed_rng.network_link(kernel));
    assert(failed_rng.shutdown_stop_producers(kernel).code() == StatusCode::fault);
    assert(failed_rng.shutdown_stop_producers(kernel).code() == StatusCode::fault);
    assert(!kernel.source && rng.stops == 2 && nic.stops == 2);
}
