#pragma once

// Shutdown admission of the Virtio NIC (drivers/virtio/net.cpp). A link that
// was never started, or was stopped cleanly, has nothing to retire. A started,
// healthy link is admitted: the distribution stops it once during producer
// retirement (SystemGuiRuntime::shutdown_stop_producers), and the device reset
// acknowledges DMA quiescence. A failed or quarantined link refuses, and
// transmit descriptors the device still owns are in-flight work (busy).

#include <ok/core/types.hpp>

namespace os::drivers
{
struct NetShutdownState
{
    bool owned{}, active{}, retired{};
    // The device reports DRIVER_OK without NEEDS_RESET (status 15).
    bool device_ready{};
    ok::usize transmit_outstanding{};
};

[[nodiscard]] constexpr ok::Status net_shutdown_admission(const NetShutdownState &state)
{
    if (!state.owned && !state.active && !state.retired) return {};
    if (state.retired || !state.owned || !state.active || !state.device_ready)
        return ok::Status::unsupported("Virtio net link failed or is quarantined");
    if (state.transmit_outstanding)
        return ok::Status::busy("Virtio net transmit descriptors are still owned by the device");
    return {};
}
} // namespace os::drivers
