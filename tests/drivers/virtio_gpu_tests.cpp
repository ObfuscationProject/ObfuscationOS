// Drive the real control queue with a transport that withholds one completion.
#include "dma_queue_model.hpp"
#include "drivers/virtio/transport.hpp"
#include "module_shutdown_model.hpp"

#include <cstring>

namespace os::drivers::virtio
{
struct TestGpu
{
    inline static bool stall{}, stuck_reset{}, wrong_chain{};
    inline static unsigned submissions{}, discoveries{};
    inline static u8 state{};
    Ring<8>* ring{};

    u8 status() const
    {
        return state;
    }

    void status(u8 value)
    {
        if (value || !stuck_reset)
        {
            state = value;
        }
    }

    ok::Status setup(u16, u16, const void* descriptors, const void*, const void*)
    {
        ring = reinterpret_cast<Ring<8>*>(const_cast<void*>(descriptors));
        return ok::Status::success();
    }

    void notify(u16)
    {
        ++submissions;
        if (!stall)
        {
            const u32 answer = little(u32{little(ring->descriptors[1].length) == 408 ? 0x1101u : 0x1100u});
            std::memcpy(reinterpret_cast<void*>(little(ring->descriptors[1].address)), &answer, sizeof(answer));
            ring->used.ring[little(ring->used.index) % 8].id = little(u32{wrong_chain});
            ring->used.index = ring->available.index;
        }
    }

    void acknowledge()
    {
    }
};

ok::Status discover(TestGpu&, u32, usize)
{
    ++TestGpu::discoveries;
    return ok::Status::success();
}

ok::Status negotiate(TestGpu& device)
{
    device.status(11);
    return ok::Status::success();
}
} // namespace os::drivers::virtio

ok::Status ok::native_module_withdraw_device(const NativeModuleContext&, std::string_view)
{
    return {};
}

namespace ok::arch
{
bool fail_clock{}, frozen{};
u64 ticks{};

Status initialize_clock()
{
    return Status::success();
}

Result<u64> monotonic_nanoseconds()
{
    if (fail_clock)
    {
        return Status::io_error("clock");
    }
    if (frozen)
    {
        return ticks;
    }
    return ticks += 3'000'000'000;
}
} // namespace ok::arch

#define Transport TestGpu
#include "drivers/display/virtio_gpu.cpp"
#undef Transport

int main()
{
    using Device = vio::TestGpu;
    NativeModuleContext context{};
    refuse_registration = true;
    assert(!init(context) && !Device::discoveries);
    refuse_registration = false;
    Device::stall = Device::stuck_reset = true;
    assert(!init(context) && charges == 1 && !gpu.framebuffer());
    assert(!gpu.initialize(context));
    Device::stuck_reset = false;
    assert(gpu.reset() && charges == 0);
    Device::stall = false;
    registered_shutdown = nullptr;
    assert(init(context) && gpu.set_mode(1) && gpu.activate());
    Device::wrong_chain = true;
    assert(!gpu.flush(0, 0, 1, 1) && !gpu.framebuffer());
    Device::wrong_chain = false;
    assert(gpu.activate() && gpu.flush(0, 0, 1, 1));
    Device::stall = true;
    assert(!gpu.flush(0, 0, 1, 1));
    assert(!gpu.framebuffer() && !registered_shutdown(ModuleShutdownPhase::capability));
    auto count = Device::submissions;
    auto request = memory_->request;
    memory_->response[0] = std::byte{42};
    assert(!gpu.flush(0, 0, 1, 1) && memory_->response[0] == std::byte{42});
    assert(Device::submissions == count && request == memory_->request);
    memory_->control.used.index = memory_->control.available.index;
    Device::stall = false;
    Device::stuck_reset = true;
    assert(!gpu.deactivate() && !gpu.activate() && !gpu.set_mode(1));
    assert(count == Device::submissions && request == memory_->request && !gpu.framebuffer());
    assert(!gpu.mode_count());
    Device::stuck_reset = false;
    Device::state = 0;
    assert(gpu.mode_count() == mode_total && !gpu.framebuffer());
    assert(gpu.activate() && gpu.active_mode() == 1 && gpu.framebuffer() && gpu.flush(0, 0, 1, 1));
    assert(Device::discoveries == 1 && charges == 1);
    arch::fail_clock = true;
    assert(!gpu.flush(0, 0, 1, 1) && !gpu.framebuffer());
    arch::fail_clock = false;
    assert(gpu.activate() && gpu.flush(0, 0, 1, 1));
    Device::stall = true;
    assert(!gpu.flush(0, 0, 1, 1) && gpu.mode_count() == mode_total);
    assert(!gpu.activate() && !gpu.mode_count() && !gpu.framebuffer());
    assert(charges == 1);
    arch::ticks += 30'000'000'000ULL;
    assert(gpu.mode_count() == mode_total);
    Device::stall = false;
    assert(gpu.activate() && gpu.flush(0, 0, 1, 1));
    using enum ModuleShutdownPhase;
    assert(registered_shutdown(capability) && registered_shutdown(preflight));
    Device::state |= 64;
    assert(!registered_shutdown(capability));
    Device::state = 15;
    Device::stuck_reset = true;
    arch::frozen = true;
    count = Device::submissions;
    assert(!registered_shutdown(stop) && charges == 1);
    assert(gpu.deactivate() && !gpu.activate() && Device::submissions == count);
    Device::stuck_reset = false;
    assert(gpu.reset() && !charges);
    VirtioGpu clean;
    assert(clean.initialize(context) && clean.activate());
    assert(clean.shutdown(stop) && charges == 1 && Device::state == 0);
    assert(clean.deactivate() && !clean.activate() && clean.reset() && !charges);
}
