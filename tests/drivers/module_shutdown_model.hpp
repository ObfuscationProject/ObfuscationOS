#pragma once

#include <ok/core/module_abi.hpp>

namespace ok
{
ModuleShutdown shutdown_callback{};
bool refuse_registration{};

Status native_module_register_shutdown(const NativeModuleContext&, ModuleShutdown callback)
{
    if (refuse_registration)
    {
        return Status::busy();
    }
    shutdown_callback = callback;
    return {};
}
} // namespace ok
