#pragma once

#include <ok/core/module_abi.hpp>

#include <cassert>

namespace ok
{
inline ModuleShutdown registered_shutdown{};
inline bool refuse_registration{};

Status native_module_register_shutdown(const NativeModuleContext&, ModuleShutdown callback)
{
    if (refuse_registration)
    {
        return Status::denied("registration refused");
    }
    assert(callback && !registered_shutdown);
    registered_shutdown = callback;
    return {};
}
} // namespace ok
