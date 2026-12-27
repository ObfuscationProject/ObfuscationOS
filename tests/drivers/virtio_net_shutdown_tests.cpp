// Shutdown admission of the Virtio NIC (drivers/virtio/net_shutdown.hpp), the
// policy VirtioNetDevice::shutdown_preflight applies to its ledger and device
// status. Hosted model: no device, DMA or guest.
#include "drivers/virtio/net_shutdown.hpp"

#include <cstdio>
#include <cstdlib>

namespace
{
ok::usize checks{};

void check(bool passed, int line)
{
    ++checks;
    if (!passed)
    {
        std::fprintf(stderr, "NET_SHUTDOWN_FAIL line=%d\n", line);
        std::abort();
    }
}

#define CHECK(condition) check((condition), __LINE__)
using namespace os::drivers;
} // namespace

int main()
{
    using enum ok::StatusCode;
    for (unsigned bits = 0; bits < 16; ++bits)
    {
        const NetShutdownState state{(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0, (bits & 8) != 0};
        const bool unused = !state.owned && !state.active && !state.retired;
        const bool healthy = state.owned && state.active && !state.retired && state.device_ready;
        CHECK(net_shutdown_capability(state).ok() == (unused || healthy));
    }
    net_detail::Ownership tx;
    net_detail::UsedElement entries[net_detail::queue_size]{{1, 0}, {0, 0}};
    ok::usize pending = 99;
    const auto sample = [&](ok::u16 used)
    {
        const auto result = reap_transmit(
            tx,
            used,
            net_detail::queue_size,
            [&](ok::u16 index) { return entries[index % net_detail::queue_size]; }
        );
        return transmit_sample(tx, result.status(), pending);
    };
    CHECK(tx.publish(0, 72).ok() && tx.publish(1, 72).ok());
    for (unsigned attempt = 0; attempt < 65536; ++attempt)
    {
        CHECK(sample(0).code() == would_block && pending == 2);
    }
    CHECK(sample(3).code() == fault && pending == 2);
    entries[1] = {1, 0};
    CHECK(sample(2).code() == fault && pending == 1 && tx.owns(0) && !tx.owns(1));
    entries[1] = {0, 1};
    CHECK(sample(2).code() == fault && pending == 1);
    entries[1] = {0, 0};
    CHECK(sample(2).ok() && !pending);
    for (unsigned i = 2; i < 65536; ++i)
    {
        CHECK(tx.publish(0, 72).ok());
        entries[i % net_detail::queue_size] = {0, 0};
        CHECK(sample(tx.published()).ok() && !pending);
    }
    CHECK(!tx.consumed());
    for (ok::u16 i = 0; i < net_detail::queue_size; ++i)
    {
        CHECK(tx.publish(i, 72).ok());
    }
    CHECK(!tx.free_descriptor());
    entries[0] = {6, 0};
    CHECK(sample(1).code() == would_block && pending == 7);
    CHECK(tx.free_descriptor().value() == 6 && tx.publish(6, 72).ok());
    CHECK(sample(1).code() == would_block && pending == 8);
    std::printf("NET_SHUTDOWN_PASS scope=hosted-model checks=%zu\n", checks);
}
