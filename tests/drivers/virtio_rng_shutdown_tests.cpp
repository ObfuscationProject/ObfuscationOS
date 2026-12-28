#include "drivers/virtio/rng_module.cpp"
#include "module_shutdown_model.hpp"

namespace
{
struct Source final : driver::EntropySource
{
    Status fill(std::span<std::byte>) override
    {
        return {};
    }
} source, other;

unsigned probes{}, stops{};
Status health{}, reset_result{};
} // namespace

namespace os::drivers
{
Result<driver::EntropySource*> probe_virtio_rng()
{
    ++probes;
    return &::source;
}

Status capability_virtio_rng_shutdown(const driver::EntropySource* owner)
{
    return owner == &::source ? health : Status::unsupported();
}

Status abort_virtio_rng_probe()
{
    std::abort();
}

Status preflight_virtio_rng_shutdown(const driver::EntropySource*)
{
    return Status::busy("request in flight");
}

Status stop_virtio_rng_shutdown(const driver::EntropySource*)
{
    ++stops;
    return reset_result;
}
} // namespace os::drivers

namespace
{
bool pinned{};
} // namespace

ok::Result<void*> ok::native_module_allocate(const NativeModuleContext&, usize, AllocationContext)
{
    pinned = true;
    return &pinned;
}

ok::Status ok::native_module_free(const NativeModuleContext&, void*, usize)
{
    pinned = false;
    return {};
}

ok::Status ok::native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass,
    std::string_view,
    std::string_view interface,
    void* object
)
{
    assert(interface == "os.driver.entropy.v2" && object == &entropy);
    return {};
}

int main()
{
    using enum ModuleShutdownPhase;
    NativeModuleContext context{};
    refuse_registration = true;
    assert(!init(context) && !probes);
    refuse_registration = false;
    assert(init(context) && registered_shutdown && probes == 1);
    assert(registered_shutdown(capability) && registered_shutdown(preflight));
    assert(!entropy.preflight_shutdown());
    entropy.source_ = &other;
    assert(!registered_shutdown(capability));
    entropy.source_ = &source;
    health = Status::fault();
    assert(!registered_shutdown(preflight));
    health = {};
    assert(!registered_shutdown(stop) && !stops);
    reset_result = Status::fault();
    assert(!entropy.stop_shutdown() && !registered_shutdown(stop) && stops == 1);
    reset_result = {};
    assert(entropy.stop_shutdown() && registered_shutdown(stop) && stops == 2);
}
