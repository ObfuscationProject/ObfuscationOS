#pragma once

#include "net_queue.hpp"

namespace os::drivers
{
struct NetShutdownState
{
    bool owned{}, active{}, retired{}, device_ready{};
};

[[nodiscard]] constexpr ok::Status net_shutdown_capability(const NetShutdownState& state)
{
    if (!state.owned && !state.active && !state.retired)
    {
        return {};
    }
    if (state.retired || !state.owned || !state.active || !state.device_ready)
    {
        return ok::Status::unsupported("Virtio net link failed or is quarantined");
    }
    return {};
}

// A stalled backend still owns its frames. Observe progress without reaping.
template <class Entry>
[[nodiscard]] ok::Status net_shutdown_transmit(net_detail::Ownership ledger, ok::u16 used, bool final, Entry entry)
{
    if (static_cast<ok::u16>(used - ledger.consumed()) > ledger.count())
    {
        return ok::Status::fault("Virtio net TX used index exceeds published work");
    }
    // Check duplicate IDs and invalid lengths on a copy of the CPU ledger.
    while (ledger.consumed() != used)
    {
        const auto item = entry(ledger.consumed());
        if (auto result = ledger.complete_transmit(used, item.id, item.length); !result)
        {
            return result.status();
        }
    }
    if (used != ledger.published())
    {
        return final ? ok::Status::busy("Virtio net TX still owned by device")
                     : ok::Status::would_block("Virtio net TX drain pending");
    }
    return {};
}
} // namespace os::drivers
