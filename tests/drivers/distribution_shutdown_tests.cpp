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
struct Link final : drivers::EthernetDriver
{
    bool live{};
    mutable unsigned samples{};
    unsigned stops{};
    Status health{}, drain{}, stop_result{};

    Status start() override
    {
        live = true;
        return {};
    }

    Status stop() override
    {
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

    Status shutdown_transmit_idle() const override
    {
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
        std::abort();
    }

    Result<usize> poll_transmit(usize) override
    {
        std::abort();
    }

    usize transmit_credit() const override
    {
        std::abort();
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
    Kernel kernel;
    DistributionRuntime runtime;
    assert(runtime.self_test(kernel));
    assert(!runtime.shutdown_capability(kernel));
    Kernel wrong;
    entropy = nullptr;
    assert(runtime.shutdown_capability(kernel) && runtime.shutdown_preflight(kernel));
    assert(!runtime.shutdown_capability(wrong) && !runtime.shutdown_preflight(wrong));
    assert(!runtime.shutdown_transmit_idle(kernel) && !nic.samples);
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
    assert(runtime.shutdown_transmit_idle(kernel).code() == StatusCode::would_block && nic.samples == 1);
    current = &other;
    other.live = true;
    assert(!runtime.shutdown_transmit_idle(kernel) && !runtime.shutdown_capability(kernel));
    current = &nic;
    nic.drain = {};
    assert(runtime.shutdown_transmit_idle(kernel) && nic.samples == 2);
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
    assert(!kernel.source && rng.stops == 1 && nic.stops == 1);

    DistributionRuntime failed_rng;
    kernel.source = &rng;
    rng.reset = Status::fault();
    assert(failed_rng.self_test(kernel) && failed_rng.network_link(kernel));
    assert(failed_rng.shutdown_stop_producers(kernel).code() == StatusCode::fault);
    assert(failed_rng.shutdown_stop_producers(kernel).code() == StatusCode::fault);
    assert(!kernel.source && rng.stops == 2 && nic.stops == 1);
}
