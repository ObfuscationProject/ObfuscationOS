#pragma once

#include <ok/core/module_services.hpp>

namespace os::drivers
{
// Static DMA and early PCI writes need a charge until ownership transfers.
// Coherent storage already charges the module.
enum class StartupCharge
{
    none,
    provisional
};

template <StartupCharge Charge = StartupCharge::none, class Start, class Rollback>
ok::Status start_driver(const ok::NativeModuleContext& context, Start start, Rollback rollback)
{
    void* pin = nullptr;
    if constexpr (Charge == StartupCharge::provisional)
    {
        auto allocation = ok::native_module_allocate(context, 1);
        if (!allocation)
        {
            return allocation.status();
        }
        pin = allocation.value();
    }
    auto status = start();
    if (!status)
    {
        if (auto stopped = rollback(); !stopped)
        {
            return stopped;
        }
    }
    if constexpr (Charge == StartupCharge::provisional)
    {
        if (auto released = ok::native_module_free(context, pin, 1); !released)
        {
            if (status)
            {
                static_cast<void>(rollback());
            }
            return released;
        }
    }
    return status;
}

// The loader serializes init and phased shutdown. Only a completed start
// qualifies for inventory, but even a failed probe may need a final stop.
template <auto Handler>
class DriverModule
{
public:
    template <StartupCharge Charge = StartupCharge::none, class Start, class Rollback>
    static ok::Status load(const ok::NativeModuleContext& context, Start start, Rollback rollback)
    {
        if (auto status = ok::native_module_register_shutdown(context, dispatch); !status)
        {
            return status;
        }
        auto status = start_driver<Charge>(context, start, rollback);
        published_ = status.ok();
        return status;
    }

    template <class Start>
    static ok::Status load(const ok::NativeModuleContext& context, Start start)
    {
        return load(context, start, [] { return ok::Status{}; });
    }

private:
    static ok::Status dispatch(ok::ModuleShutdownPhase phase)
    {
        if (phase != ok::ModuleShutdownPhase::stop && !published_)
        {
            return ok::Status::unsupported("driver publication incomplete");
        }
        return Handler(phase);
    }

    inline static bool published_{};
};
} // namespace os::drivers
