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
    if (!passed) { std::fprintf(stderr, "NET_SHUTDOWN_FAIL line=%d\n", line); std::abort(); }
}
#define CHECK(condition) check((condition), __LINE__)
using os::drivers::NetShutdownState;
using os::drivers::net_shutdown_admission;
constexpr ok::StatusCode code(const NetShutdownState &state) { return net_shutdown_admission(state).code(); }
}

int main()
{
    using enum ok::StatusCode;
    // Never started, or stopped cleanly (stop() clears the owner): nothing to retire.
    static_assert(code({}) == ok);
    CHECK(code({}) == ok);
    // A started, healthy, idle link is admitted; the consumer stops it once.
    CHECK(code({.owned = true, .active = true, .device_ready = true}) == ok);
    // Published transmit descriptors the device has not used are in-flight work.
    for (ok::usize outstanding : {1u, 3u, 8u})
        CHECK(code({.owned = true, .active = true, .device_ready = true, .transmit_outstanding = outstanding}) == busy);
    // A failed or quarantined link refuses, whatever its ledger says.
    CHECK(code({.owned = true, .active = true, .device_ready = false}) == unsupported); // NEEDS_RESET
    CHECK(code({.owned = true, .active = false}) == unsupported);                       // failed reset in stop()
    CHECK(code({.owned = true, .active = false, .retired = true}) == unsupported);
    CHECK(code({.retired = true}) == unsupported);
    CHECK(code({.active = true}) == unsupported);                                       // not this device's link
    CHECK(code({.owned = true, .active = true, .retired = true, .device_ready = true}) == unsupported);
    CHECK(code({.owned = true, .active = true, .device_ready = false, .transmit_outstanding = 2}) == unsupported);
    // Exhaustive: admitted only when unused, or owned, active, ready, not retired and idle.
    for (unsigned bits = 0; bits < 32; ++bits)
    {
        const NetShutdownState state{(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0, (bits & 8) != 0,
                                     (bits & 16) ? 1u : 0u};
        const bool unused = !state.owned && !state.active && !state.retired;
        const bool healthy = state.owned && state.active && !state.retired && state.device_ready;
        const auto result = code(state);
        if (unused) CHECK(result == ok);
        else if (!healthy) CHECK(result == unsupported);
        else CHECK(result == (state.transmit_outstanding ? busy : ok));
    }
    std::printf("NET_SHUTDOWN_PASS scope=hosted-model checks=%zu\n", checks);
}
