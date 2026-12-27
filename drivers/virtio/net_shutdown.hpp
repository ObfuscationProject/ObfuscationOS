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

// Sample once. Keep credits from the valid prefix even if a later ID is corrupt.
template <class Entry>
[[nodiscard]] ok::Result<ok::usize> reap_transmit(
    net_detail::Ownership& ledger,
    ok::u16 used,
    ok::usize budget,
    Entry entry
)
{
    if (static_cast<ok::u16>(used - ledger.consumed()) > ledger.count())
    {
        return ok::Status::fault("Virtio net TX used index exceeds published work");
    }
    ok::usize reaped{};
    while (reaped < budget && ledger.consumed() != used)
    {
        const auto item = entry(ledger.consumed());
        if (auto result = ledger.complete_transmit(used, item.id, item.length); !result)
        {
            return result.status();
        }
        ++reaped;
    }
    return reaped;
}

inline ok::Status transmit_sample(const net_detail::Ownership& ledger, ok::Status status, ok::usize& pending)
{
    pending = ledger.count();
    return status && pending ? ok::Status::would_block("Virtio net TX drain pending") : status;
}
} // namespace os::drivers
