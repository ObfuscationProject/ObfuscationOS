#pragma once
#include <ok/core/module_services.hpp>

#include <cassert>

namespace ok
{
inline unsigned pins{};

Result<void*> native_module_allocate(const NativeModuleContext&, usize bytes, AllocationContext)
{
    assert(bytes == 1);
    ++pins;
    return &pins;
}

Status native_module_free(const NativeModuleContext&, void* ptr, usize bytes)
{
    assert(bytes == 1 && ptr == &pins && pins);
    --pins;
    return {};
}
} // namespace ok
