#pragma once

#include <ok/arch/clock.hpp>
#include "../pci/config.hpp"
#include "poll.hpp"

namespace os::drivers::detail
{
template <class Transport>
ok::Status reset_device(
    Transport& transport,
    const WaitSubject& subject,
    ok::u64 timeout,
    ok::Result<ok::u64> started = ok::arch::monotonic_nanoseconds()
)
{
    if (!started)
    {
        return started.status();
    }
    transport.status(0);
    return poll_until(
        subject,
        [&] { return transport.status() == 0; },
        [] { return ok::arch::monotonic_nanoseconds(); },
        started.value(),
        timeout
    );
}

// Block and entropy keep their static queues on any failed reset. `claimed`
// stays set while the device may still know them.
template <class Transport, class Start>
ok::Status probe_device(Transport& transport, bool& claimed, const WaitSubject& subject, ok::u64 timeout, Start start)
{
    if (auto status = transport.discover(); !status)
    {
        return status;
    }
    if (auto status = ok::arch::initialize_clock(); !status)
    {
        pci::rollback_probe(transport);
        return status;
    }
    const auto started = ok::arch::monotonic_nanoseconds();
    if (!started)
    {
        pci::rollback_probe(transport);
        return started.status();
    }
    claimed = true;
    if (auto status = reset_device(transport, subject, timeout, started); !status)
    {
        return status;
    }
    const auto status = start();
    if (!status && reset_device(transport, subject, timeout))
    {
        claimed = false;
        pci::rollback_probe(transport);
    }
    return status;
}
} // namespace os::drivers::detail
