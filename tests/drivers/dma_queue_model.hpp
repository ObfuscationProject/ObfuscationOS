#pragma once
#include <ok/core/module_services.hpp>

#include <cassert>
#include <cstdlib>

namespace ok
{
unsigned charges, publications, refuse;

Result<DmaCoherentBuffer> native_module_dma_allocate_coherent(const NativeModuleContext&, usize bytes, u64)
{
    auto* p = std::aligned_alloc(4096, bytes);
    assert(p);
    ++charges;
    return DmaCoherentBuffer{p, reinterpret_cast<uptr>(p), {}, bytes};
}

Status native_module_dma_free_coherent(const DmaCoherentBuffer& buffer)
{
    assert(charges);
    --charges;
    std::free(buffer.cpu);
    return Status::success();
}

Status native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass,
    std::string_view,
    std::string_view,
    void*
)
{
    return ++publications == refuse ? Status::busy("publish") : Status::success();
}
} // namespace ok
