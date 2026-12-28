#pragma once
#include "../pci/config.hpp"
#include "reset.hpp"

namespace os::drivers::detail
{
using virtio::reset_device;

template <class Transport>
ok::Status abort_probe(Transport& transport, bool& claimed, const WaitSubject& subject, ok::u64 timeout)
{
    if (claimed)
    {
        if (auto status = reset_device(transport, subject, timeout); !status)
        {
            return status;
        }
        claimed = false;
    }
    return pci::rollback_probe(transport).status();
}

template <class Transport, class Start>
ok::Status probe_device(Transport& transport, bool& claimed, const WaitSubject& subject, ok::u64 timeout, Start start)
{
    if (auto status = transport.discover(); !status)
    {
        return status;
    }
    claimed = true;
    auto status = ok::arch::initialize_clock();
    if (status)
    {
        status = reset_device(transport, subject, timeout);
    }
    if (status)
    {
        status = start();
    }
    if (!status)
    {
        if (auto restored = abort_probe(transport, claimed, subject, timeout); !restored)
        {
            return restored;
        }
    }
    return status;
}
} // namespace os::drivers::detail
