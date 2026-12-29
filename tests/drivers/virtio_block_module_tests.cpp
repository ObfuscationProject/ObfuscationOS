#include "drivers/virtio/block_module.cpp"
#include "module_shutdown_model.hpp"

#include <cstdlib>

namespace
{
struct Disk final : driver::BlockDevice
{
    driver::BlockGeometry geometry() const override
    {
        std::abort();
    }

    Status read_blocks(u64, std::span<std::byte>) override
    {
        std::abort();
    }

    Status write_blocks(u64, std::span<const std::byte>) override
    {
        std::abort();
    }
} original, other;

unsigned probes{};
Status health{};
} // namespace

namespace ok
{
Result<void*> native_module_allocate(const NativeModuleContext&, usize, AllocationContext)
{
    return &probes;
}

Status native_module_free(const NativeModuleContext&, void*, usize)
{
    return {};
}
} // namespace ok

namespace os::drivers
{
Result<driver::BlockDevice*> probe_installation_peer()
{
    return &other;
}

Status abort_virtio_block_probe()
{
    std::abort();
}

Result<driver::BlockDevice*> probe_virtio_block()
{
    ++probes;
    return &original;
}

Status capability_virtio_block_shutdown(const driver::BlockDevice& owner)
{
    return &owner == &original ? health : Status::unsupported();
}

Status preflight_virtio_block_shutdown(const driver::BlockDevice&)
{
    std::abort();
}

Status stop_virtio_block_shutdown(const driver::BlockDevice&)
{
    std::abort();
}
} // namespace os::drivers

ok::Status ok::native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass kind,
    std::string_view name,
    std::string_view interface,
    void* object
)
{
    assert(
        kind == ModuleDeviceClass::block && name == "virtio-blk0" && interface == "os.driver.block.v3"
        && object == &::block
    );
    return {};
}

int main()
{
    NativeModuleContext context{};
    refuse_registration = true;
    assert(!init(context) && !probes);
    refuse_registration = false;
    assert(init(context) && registered_shutdown && probes == 1);
    assert(::block.installation_peer().value() == &other && &::block.device() == &original);
    using enum ModuleShutdownPhase;
    for (auto phase : {capability, preflight, stop})
    {
        ::block.device_ = &other;
        assert(!registered_shutdown(phase));
        ::block.device_ = &original;
        health = Status::fault();
        assert(registered_shutdown(phase) && !::block.shutdown_capability());
        health = {};
        assert(registered_shutdown(phase));
    }
    assert(probes == 1);
}
