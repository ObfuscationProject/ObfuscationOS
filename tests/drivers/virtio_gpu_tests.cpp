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
    inline static unsigned stall_at{}, submissions{}, acknowledgements{}, discoveries{};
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
        if (!stall && submissions != stall_at)
        {
            complete(*ring);
        }
    }

    static void complete(Ring<8>& queue)
    {
        auto* ring = &queue;
        const u32 answer = little(u32{little(ring->descriptors[1].length) == 408 ? 0x1101u : 0x1100u});
        std::memcpy(reinterpret_cast<void*>(little(ring->descriptors[1].address)), &answer, sizeof(answer));
        ring->used.ring[little(ring->used.index) % 8].id = little(u32{wrong_chain});
        ring->used.index = ring->available.index;
    }

    void acknowledge()
    {
        ++acknowledgements;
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
    for (bool broken_clock : {false, true})
    {
        arch::fail_clock = broken_clock;
        Device::stall = true;
        auto status = gpu.flush(0, 0, 1, 1);
        assert(!status && (broken_clock || status.code() == StatusCode::would_block));
        arch::fail_clock = false;
        assert(gpu.framebuffer() && Device::state == 15);
        auto count = Device::submissions;
        auto acknowledged = Device::acknowledgements;
        memory_->response[0] = std::byte{42};
        Memory saved;
        std::memcpy(&saved, memory_.operator->(), sizeof(saved));
        assert(gpu.deactivate().code() == StatusCode::would_block);
        assert(gpu.activate().code() == StatusCode::would_block);
        assert(gpu.flush(1, 2, 3, 4).code() == StatusCode::would_block);
        assert(gpu.set_mode(2).code() == StatusCode::would_block);
        assert(Device::submissions == count && !std::memcmp(&saved, memory_.operator->(), sizeof(saved)));

        // The old reply cannot complete the next transfer.
        auto& ring = memory_->control;
        Device::complete(ring);
        assert(gpu.flush(1, 2, 3, 4).code() == StatusCode::would_block);
        assert(Device::acknowledgements == acknowledged + 1 && Device::submissions == count + 1);
        Device::complete(ring);
        Device::stall = false;
        assert(gpu.activate() && gpu.flush(1, 2, 3, 4));
        assert(Device::acknowledgements == acknowledged + 5 && Device::discoveries == 1);
    }
    // Delay create, attach, scanout and the old resource's unref in turn.
    for (unsigned step = 1; step <= 4; ++step)
    {
        Device::stall_at = Device::submissions + step;
        auto status = gpu.set_mode(2);
        if (step < 4)
        {
            assert(status.code() == StatusCode::would_block && gpu.active_mode() == 1);
        }
        else
        {
            assert(status && gpu.active_mode() == 2);
        }
        assert(gpu.flush(0, 0, 1, 1).code() == StatusCode::would_block);
        assert(Device::submissions == Device::stall_at && Device::state == 15);
        Device::complete(memory_->control);
        assert(gpu.flush(0, 0, 1, 1));
        // Restore the previous scanout if necessary, and free any abandoned id.
        assert(Device::submissions == Device::stall_at + 2 + (step < 4) + (step == 3));
        assert(gpu.set_mode(2) && gpu.set_mode(1));
    }
    // The next mode switch must follow the scanout the device actually selected.
    for (bool enable : {false, true})
    {
        Device::stall_at = Device::submissions + 1;
        auto status = enable ? gpu.activate() : gpu.deactivate();
        assert(status.code() == StatusCode::would_block);
        assert(gpu.set_mode(2).code() == StatusCode::would_block);
        Device::complete(memory_->control);
        assert(gpu.set_mode(2) && Device::submissions == Device::stall_at + 3 + enable);
        assert(gpu.set_mode(1));
    }
    Device::wrong_chain = true;
    assert(!gpu.flush(0, 0, 1, 1) && !gpu.framebuffer());
    assert(!registered_shutdown(ModuleShutdownPhase::capability));
    Device::wrong_chain = false;
    auto count = Device::submissions;
    auto request = memory_->request;
    Device::stuck_reset = true;
    assert(!gpu.deactivate() && !gpu.activate() && !gpu.set_mode(1));
    assert(count == Device::submissions && request == memory_->request && !gpu.framebuffer());
    assert(!gpu.mode_count());
    Device::stuck_reset = false;
    Device::state = 0;
    assert(gpu.mode_count() == mode_total && !gpu.framebuffer());
    assert(gpu.activate() && gpu.active_mode() == 1 && gpu.framebuffer() && gpu.flush(0, 0, 1, 1));
    assert(Device::discoveries == 1 && charges == 1);
    Device::wrong_chain = true;
    assert(!gpu.flush(0, 0, 1, 1) && gpu.mode_count() == mode_total);
    assert(!gpu.activate() && !gpu.mode_count() && !gpu.framebuffer());
    Device::wrong_chain = false;
    assert(charges == 1);
    arch::ticks += 30'000'000'000ULL;
    assert(gpu.mode_count() == mode_total);
    Device::stall = true;
    assert(gpu.activate().code() == StatusCode::would_block && !gpu.framebuffer());
    count = Device::submissions;
    assert(gpu.activate().code() == StatusCode::would_block && Device::submissions == count && Device::state == 15);
    Device::complete(memory_->control);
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
