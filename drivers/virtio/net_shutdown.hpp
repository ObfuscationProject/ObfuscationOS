#pragma once

// Shutdown admission of the Virtio NIC (drivers/virtio/net.cpp). A link that
// was never started, or was stopped cleanly, has nothing to retire. A started,
// healthy link is admitted: the distribution stops it once during producer
// retirement (SystemGuiRuntime::shutdown_stop_producers), and the device reset
// acknowledges DMA quiescence. A failed or quarantined link refuses.
// Transmit descriptors the device still owns are in-flight work (busy) until
// the device has made no transmit progress for net_shutdown_stall_ns: a link
// whose backend never takes frames (no peer, no carrier) is then stalled, and
// the reset retires those descriptors with their frames, as an interface
// going down drops its queue.

#include <ok/core/types.hpp>

namespace os::drivers
{
// How long the device may hold transmit descriptors without completing any
// before the link counts as stalled for shutdown.
inline constexpr ok::u64 net_shutdown_stall_ns = 5'000'000'000;

struct NetShutdownState
{
    bool owned{}, active{}, retired{};
    // The device reports DRIVER_OK without NEEDS_RESET (status 15).
    bool device_ready{};
    ok::usize transmit_outstanding{};
    // The outstanding descriptors saw no completion for net_shutdown_stall_ns.
    bool transmit_stalled{};
};

[[nodiscard]] constexpr ok::Status net_shutdown_admission(const NetShutdownState& state)
{
    if (!state.owned && !state.active && !state.retired)
    {
        return {};
    }
    if (state.retired || !state.owned || !state.active || !state.device_ready)
    {
        return ok::Status::unsupported("Virtio net link failed or is quarantined");
    }
    if (state.transmit_outstanding && !state.transmit_stalled)
    {
        return ok::Status::busy("Virtio net transmit descriptors are still owned by the device");
    }
    return {};
}
} // namespace os::drivers
