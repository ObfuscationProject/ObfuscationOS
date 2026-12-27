#pragma once

#include <ok/core/module_abi.hpp>

namespace ok
{
enum class TestPhase
{
    capability,
    preflight,
    stop
};

inline Status (*display_shutdown)(TestPhase);

inline Status record_shutdown(const NativeModuleContext&, Status (*callback)(TestPhase))
{
    display_shutdown = callback;
    return {};
}
} // namespace ok

#define native_module_register_shutdown record_shutdown
