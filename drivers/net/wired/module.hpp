#pragma once

#include "driver.hpp"

namespace os::drivers::wired
{
template <Family family, class Nic = Driver<family>>
struct Module
{
    inline static constinit Nic nic{};
    static constexpr auto device = names(family).device;

    static Status shutdown(ModuleShutdownPhase phase)
    {
        switch (phase)
        {
            case ModuleShutdownPhase::capability:
                return nic.shutdown_capability();
            case ModuleShutdownPhase::preflight:
                return nic.shutdown_preflight();
            case ModuleShutdownPhase::stop:
                return nic.release();
        }
        return Status::unsupported();
    }

    static Status init(NativeModuleContext& context)
    {
        return DriverModule<shutdown>::load(
            context,
            [&]() -> Status
            {
                if (auto s = nic.probe(context); !s)
                {
                    return s;
                }
                return native_module_publish_device(
                    context,
                    ModuleDeviceClass::network,
                    device,
                    ethernet_interface,
                    static_cast<EthernetDriver*>(&nic)
                );
            },
            [] { return nic.release(); }
        );
    }

    static Status exit(NativeModuleContext& context)
    {
        if (auto s = nic.release(); !s)
        {
            return s;
        }
        return native_module_withdraw_device(context, device);
    }
};
} // namespace os::drivers::wired
