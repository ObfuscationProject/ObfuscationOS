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
    const auto sample = [&](ok::u16 used, bool final)
    {
        return net_shutdown_transmit(
            tx,
            used,
            final,
            [&](ok::u16 index) { return entries[index % net_detail::queue_size]; }
        );
    };
    CHECK(tx.publish(0, 72).ok() && tx.publish(1, 72).ok());
    CHECK(net_shutdown_capability({true, true, false, true}).ok());
    for (unsigned attempt = 0; attempt < 65536; ++attempt)
    {
        CHECK(sample(0, false).code() == would_block);
    }
    CHECK(sample(0, true).code() == busy);
    CHECK(sample(1, false).code() == would_block);
    CHECK(sample(1, true).code() == busy);
    CHECK(sample(2, false).ok());
    CHECK(sample(2, true).ok());
    entries[1] = {1, 0};
    CHECK(sample(2, false).code() == fault);
    entries[1] = {0, 1};
    CHECK(sample(2, true).code() == fault);
    entries[1] = {0, 0};
    CHECK(tx.count() == 2 && tx.consumed() == 0);
    CHECK(sample(3, false).code() == fault);
    CHECK(tx.complete_transmit(2, 1, 0).ok());
    CHECK(sample(0, true).code() == fault);
    CHECK(tx.complete_transmit(2, 0, 0).ok());
    entries[0] = {};
    for (unsigned i = 2; i < 65536; ++i)
    {
        CHECK(tx.publish(0, 72).ok());
        CHECK(sample(tx.published(), true).ok());
        CHECK(tx.complete_transmit(tx.published(), 0, 0).ok());
    }
    std::printf("NET_SHUTDOWN_PASS scope=hosted-model checks=%zu\n", checks);
}
