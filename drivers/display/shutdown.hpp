#pragma once

#include <ok/core/module_abi.hpp>

namespace os::drivers
{
// Older SDKs retire displays through module exit alone.
template <auto& Device, class Context>
ok::Status register_display_shutdown(const Context& context)
{
    auto callback = [](auto phase) -> ok::Status { return Device.settle(phase == decltype(phase)::stop); };
    if constexpr (requires { native_module_register_shutdown(context, callback); })
    {
        return native_module_register_shutdown(context, callback);
    }
    return {};
}
} // namespace os::drivers
