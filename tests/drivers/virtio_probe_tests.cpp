// Run both module entry points against a failing publication and probe.
#include <ok/core/module_services.hpp>
#include "module_shutdown_model.hpp"
#include "traffic_model.hpp"

#include <cassert>
#undef OK_NATIVE_MODULE
#define OK_NATIVE_MODULE(name, version, init, exit)
#define shutdown block_shutdown
#define init block_init
#include "../../drivers/virtio/block_module.cpp"
#undef init
#undef shutdown
#define init rng_init
#define shutdown rng_shutdown
#include "../../drivers/virtio/rng_module.cpp"
[[maybe_unused]] auto rng_exit = static_cast<ok::Status (*)(ok::NativeModuleContext&)>(exit);
#undef init
#undef shutdown

namespace
{
bool broken_probe, stuck, pinned;
unsigned stopped;

struct Disk final : driver::BlockDevice
{
    driver::BlockGeometry geometry() const override
    {
        return {};
    }

    Status read_blocks(u64, std::span<std::byte>) override
    {
        return {};
    }

    Status write_blocks(u64, std::span<const std::byte>) override
    {
        return {};
    }
} disk;

struct Rng final : driver::EntropySource
{
    Status fill(std::span<std::byte>) override
    {
        return {};
    }
} rng;
} // namespace

namespace ok
{
Result<void*> native_module_allocate(const NativeModuleContext&, usize, AllocationContext)
{
    pinned = true;
    return &pinned;
}

Status native_module_free(const NativeModuleContext&, void*, usize)
{
    pinned = false;
    return {};
}

Status native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass,
    std::string_view,
    std::string_view,
    void*
)
{
    return Status::fault("publication failed");
}

Status native_module_withdraw_device(const NativeModuleContext&, std::string_view)
{
    return {};
}
} // namespace ok

namespace os::drivers
{
Result<driver::BlockDevice*> probe_installation_peer()
{
    std::abort();
}

Result<driver::BlockDevice*> probe_virtio_block(const NativeModuleContext* context)
{
    assert(context);
    if (broken_probe)
    {
        return Status::fault("queue failed");
    }
    return &disk;
}

Result<driver::EntropySource*> probe_virtio_rng()
{
    if (broken_probe)
    {
        return Status::fault("queue failed");
    }
    return &rng;
}

Status abort_virtio_block_probe()
{
    ++stopped;
    return stuck ? Status::fault("reset failed") : Status::success();
}

Status abort_virtio_rng_probe()
{
    return abort_virtio_block_probe();
}

Status capability_virtio_block_shutdown(const driver::BlockDevice&)
{
    return {};
}

Status capability_virtio_rng_shutdown(const driver::EntropySource*)
{
    return {};
}

Status preflight_virtio_block_shutdown(const driver::BlockDevice&)
{
    return {};
}

Status stop_virtio_block_shutdown(const driver::BlockDevice&)
{
    return {};
}

Status preflight_virtio_rng_shutdown(const driver::EntropySource*)
{
    return {};
}

Status stop_virtio_rng_shutdown(const driver::EntropySource*)
{
    return {};
}
} // namespace os::drivers

int main()
{
    NativeModuleContext context{};
    for (auto load : {block_init, rng_init})
    {
        refuse_registration = true;
        stopped = 0;
        assert(load(context).code() == StatusCode::denied && !stopped);
        refuse_registration = false;
        for (bool fail : {false, true})
        {
            broken_probe = fail;
            for (bool timeout : {false, true})
            {
                stuck = timeout;
                stopped = 0;
                registered_shutdown = nullptr;
                assert(!load(context) && registered_shutdown);
                assert(stopped == 1 && pinned == stuck);
                assert(!registered_shutdown(ModuleShutdownPhase::capability));
            }
        }
    }
}
