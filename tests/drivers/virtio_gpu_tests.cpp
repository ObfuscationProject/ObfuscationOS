// Exercise the driver's real control queue with a delayed device.
#include <ok/core/module_abi.hpp>
#include <ok/core/module_services.hpp>
#include <ok/display/device.hpp>
#include "../../drivers/virtio/transport.hpp"
#include "module_shutdown_model.hpp"

#include <cassert>
#include <cstdlib>
#include <cstring>

#include <sys/wait.h>
#include <unistd.h>

namespace os::drivers::virtio
{
u32 events;
unsigned reset_reads, delay, withdrawn;
bool resetting, publish_failed, pinned, no_memory, reject_start;

struct TestTransport
{
    u8 state{};

    u8 status() const
    {
        return resetting ? (++reset_reads > delay ? 0 : status_driver_ok) : state;
    }

    void status(u8 value)
    {
        resetting = value == 0;
        state = reject_start ? value & ~status_driver_ok : value;
    }

    ok::Status setup_dma(u16, u16, u64, u64, u64)
    {
        return ok::Status::success();
    }

    struct Config
    {
        bool load(u32 offset, std::array<u32, 1>& value) const
        {
            assert(!offset);
            value[0] = events;
            return true;
        }

        bool write32(u32 offset, u32 bits) const
        {
            assert(offset == 4 && bits == 1);
            events &= ~bits;
            return true;
        }
    };

    Config configuration() const
    {
        return {};
    }

    void notify(u16);
    void acknowledge();
};

ok::Status discover(TestTransport&, u32, usize)
{
    return ok::Status::success();
}

ok::Status negotiate(TestTransport& device)
{
    device.status(status_acknowledge | status_driver | status_features_ok);
    return ok::Status::success();
}
} // namespace os::drivers::virtio

#define Transport TestTransport
#include "../../drivers/display/virtio_gpu.cpp"
#undef Transport

namespace
{
u16 posted, acknowledged;
unsigned clock_reads, stationary;
bool frozen;
u32 reported_length;

u32 command()
{
    Header cmd;
    std::memcpy(&cmd, memory_->request.data(), sizeof(cmd));
    return vio::little(cmd.type);
}

bool stall, refuse, clock_failed, deny_map, bad_scanout;
u32 delayed, rejected, host_width = 640, host_height = 480;
usize live, limit = 9000000, unrefs, scanouts;

void complete(u32 type)
{
    auto& used = memory_->control.used;
    const auto answer = header(type);
    std::memcpy(memory_->response.data(), &answer, sizeof(answer));
    const u32 length = type == response_ok_display_info ? sizeof(DisplayInfo) : sizeof(answer);
    used.ring[acknowledged % queue_size] = {0, vio::little(reported_length ? reported_length : length)};
    used.index = vio::little(posted);
    reported_length = 0;
}

void malformed_replies()
{
    const auto original = live;
    const auto previous = unrefs;
    reported_length = sizeof(Header) + 1;
    assert(!gpu.set_mode(7) && live == original && unrefs == previous + 1);

    delayed = resource_create_2d;
    assert(gpu.set_mode(7).code() == StatusCode::would_block);
    reported_length = sizeof(Header);
    complete(response_ok_display_info);
    delayed = 0;
    assert(gpu.flush(0, 0, 1, 1) && unrefs == previous + 2 && live == original);

    const auto before = scanouts;
    bad_scanout = true;
    assert(!gpu.set_mode(7) && live == original && scanouts == before + 2);
    assert(gpu.active_mode() == 2);

    // A bad used entry cannot give the chain back or finish a frame.
    delayed = transfer_to_host_2d;
    assert(gpu.flush(0, 0, 1, 1).code() == StatusCode::would_block);
    const auto start = posted;
    complete(response_ok_nodata);
    auto& used = memory_->control.used;
    used.index = vio::little(static_cast<u16>(posted + 1));
    assert(gpu.flush(0, 0, 1, 1).code() == StatusCode::would_block && posted == start);
    used.index = vio::little(posted);
    used.ring[acknowledged % queue_size].id = vio::little(u32{1});
    assert(gpu.flush(0, 0, 1, 1).code() == StatusCode::would_block && posted == start);
    reported_length = sizeof(Header) - 1;
    complete(response_ok_nodata);
    assert(gpu.flush(0, 0, 1, 1).code() == StatusCode::would_block && command() == transfer_to_host_2d);
    assert(posted == start + 1);
    delayed = 0;
    complete(response_ok_nodata);
    assert(gpu.flush(0, 0, 1, 1));

    // A malformed late create or unref leaves the host's ownership uncertain.
    const auto attempts = unrefs;
    delayed = resource_create_2d;
    assert(gpu.set_mode(7).code() == StatusCode::would_block);
    reported_length = sizeof(Header) + 1;
    complete(response_error);
    delayed = resource_unref;
    assert(gpu.flush(0, 0, 1, 1).code() == StatusCode::would_block);
    assert(unrefs == attempts + 1 && live > original);
    reported_length = sizeof(Header) - 1;
    complete(response_ok_nodata);
    delayed = 0;
    assert(gpu.flush(0, 0, 1, 1) && unrefs == attempts + 2 && live == original);
}
} // namespace

void vio::TestTransport::notify(u16)
{
    assert(posted == acknowledged);
    ++posted;
    assert(little(memory_->control.available.index) == posted);
    if (!stall)
    {
        auto type = command();
        if (type == get_display_info)
        {
            DisplayInfo info{};
            info.modes[0].enabled = little(u32{1});
            info.modes[0].rect = rect(0, 0, host_width, host_height);
            std::memcpy(memory_->response.data(), &info, sizeof(info));
        }
        if (type == set_scanout)
        {
            ++scanouts;
            if (bad_scanout)
            {
                reported_length = sizeof(Header) - 1;
                bad_scanout = false;
            }
        }
        if (type == resource_unref)
        {
            ++unrefs;
        }
        if (type == delayed)
        {
            return;
        }
        complete(
            refuse || type == rejected ? response_error
            : type == get_display_info ? response_ok_display_info
                                       : response_ok_nodata
        );
    }
}

void vio::TestTransport::acknowledge()
{
    assert(++acknowledged == posted);
}

namespace ok
{
Result<ModuleCharRegion*> native_module_register_chrdev(
    const NativeModuleContext&,
    u32,
    u32,
    u32,
    std::string_view,
    ModuleFileOperations&,
    void*
)
{
    return Status::unsupported("model");
}

Status native_module_chrdev_add_node(const NativeModuleContext&, ModuleCharRegion*, u32, std::string_view, u32)
{
    return Status::success();
}

Status native_module_unregister_chrdev(const NativeModuleContext&, ModuleCharRegion*)
{
    return Status::success();
}

Status native_module_copy_to_user(const ModuleCall&, uptr address, const void* source, usize size)
{
    std::memcpy(reinterpret_cast<void*>(address), source, size);
    return Status::success();
}

void native_module_log(const NativeModuleContext&, std::string_view)
{
}

Result<DmaCoherentBuffer> native_module_dma_allocate_coherent(const NativeModuleContext&, usize size, u64)
{
    assert(!vio::pinned);
    if (vio::no_memory)
    {
        return Status::busy();
    }
    vio::pinned = true;
    auto* p = std::aligned_alloc(4096, size);
    assert(p);
    return DmaCoherentBuffer{p, reinterpret_cast<uptr>(p), {}, size};
}

Status native_module_dma_free_coherent(const DmaCoherentBuffer& buffer)
{
    assert(vio::pinned && (!vio::resetting || vio::reset_reads > vio::delay));
    vio::pinned = false;
    std::free(buffer.cpu);
    return {};
}

Result<void*> native_module_allocate(const NativeModuleContext&, usize size, AllocationContext)
{
    if (size > limit)
    {
        return Status::io_error("limit");
    }
    live += size;
    return std::calloc(1, size);
}

Status native_module_free(const NativeModuleContext&, void* ptr, usize size)
{
    assert(!vio::resetting || vio::reset_reads > vio::delay);
    assert(size <= live);
    live -= size;
    std::free(ptr);
    return Status::success();
}

Result<u64> native_module_dma_map(uptr address, usize, DmaDirection, u64)
{
    if (deny_map)
    {
        return Status::io_error("no mapping");
    }
    return u64{address};
}

Status native_module_dma_unmap(u64, usize, DmaDirection)
{
    assert(!vio::resetting || vio::reset_reads > vio::delay);
    return Status::success();
}

Status native_module_dma_sync_for_device(u64, usize, DmaDirection)
{
    return Status::success();
}

Status arch::initialize_clock()
{
    return Status::success();
}

Result<u64> arch::monotonic_nanoseconds()
{
    ++clock_reads;
    static u64 now{};
    if (clock_failed)
    {
        return Status::io_error("clock failed");
    }
    if (frozen && !vio::resetting)
    {
        assert(++stationary <= (1u << 20) + 1);
        return now;
    }
    now += command_timeout_ns + 1;
    return now;
}

Status native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass,
    std::string_view,
    std::string_view,
    void*
)
{
    return vio::publish_failed ? Status::fault("publish failed") : Status::success();
}

Status native_module_withdraw_device(const NativeModuleContext&, std::string_view)
{
    ++vio::withdrawn;
    return Status::success();
}
} // namespace ok

int main()
{
    // Each load gets fresh module storage.
    enum class Failure
    {
        timeout,
        short_info,
        long_info,
        stationary_clock,
        stuck,
        clock,
        publish,
        rejected_start,
        allocation,
        unload
    };
    for (auto scenario :
         {Failure::timeout,
          Failure::short_info,
          Failure::long_info,
          Failure::stationary_clock,
          Failure::stuck,
          Failure::clock,
          Failure::publish,
          Failure::rejected_start,
          Failure::allocation,
          Failure::unload})
    {
        auto child = fork();
        assert(child >= 0);
        if (!child)
        {
            NativeModuleContext context{};
            reported_length = scenario == Failure::short_info  ? sizeof(Header)
                              : scenario == Failure::long_info ? sizeof(DisplayInfo) + 1
                                                               : 0;
            frozen = scenario == Failure::stationary_clock;
            stall = frozen || scenario == Failure::timeout || scenario == Failure::stuck || scenario == Failure::clock;
            clock_failed = scenario == Failure::clock;
            vio::delay = scenario == Failure::stuck ? 100 : clock_failed ? 0 : 2;
            vio::reject_start = scenario == Failure::rejected_start;
            vio::publish_failed = scenario == Failure::publish;
            vio::no_memory = scenario == Failure::allocation;
            if (scenario == Failure::unload)
            {
                assert(init(context) && vio::pinned);
                assert(
                    registered_shutdown && registered_shutdown(ModuleShutdownPhase::capability)
                    && registered_shutdown(ModuleShutdownPhase::preflight)
                );
                delayed = resource_unref;
                assert(gpu.set_mode(1));
                const auto both = live;
                assert(both == (1024 * 768 + 800 * 600) * 4);
                vio::delay = 100;
                assert(!exit(context) && !vio::withdrawn && live == both);
                assert(!gpu.activate() && !gpu.flush(0, 0, 1, 1));
                vio::delay = vio::reset_reads + 2;
                assert(exit(context) && vio::withdrawn == 1 && !live);
            }
            else
            {
                auto status = init(context);
                assert(!status);
                if (stall)
                {
                    assert(status.code() == StatusCode::would_block || scenario == Failure::stuck);
                }
                if (scenario == Failure::short_info || scenario == Failure::long_info)
                {
                    assert(posted == 1 && acknowledged == 1);
                }
            }
            if (vio::no_memory)
            {
                assert(!posted && !vio::resetting);
            }
            else
            {
                assert((posted != 0) == !vio::reject_start);
                assert(vio::resetting && vio::reset_reads);
                assert(!live);
                assert(vio::pinned == (scenario == Failure::stuck));
                if (vio::pinned)
                {
                    complete(response_ok_display_info);
                    assert(!gpu.flush(0, 0, 1, 1));
                }
            }
            _exit(0);
        }
        int status{};
        assert(waitpid(child, &status, 0) == child && status == 0);
    }
    NativeModuleContext context{};
    refuse_registration = true;
    assert(!init(context) && !vio::pinned);
    refuse_registration = false;
    assert(gpu.initialize({}));
    assert(gpu.mode_count() == 8 && gpu.active_mode() == 2 && live == 1024 * 768 * 4);
    assert(gpu.activate());
    malformed_replies();
    // A slow card needs one transfer and one flush, even across GET_INFO.
    stall = true;
    assert(gpu.flush(0, 0, 10, 10).code() == StatusCode::would_block);
    auto polls = clock_reads;
    for (unsigned frame = 0; frame != 3; ++frame)
    {
        assert(command() == transfer_to_host_2d);
        auto start = posted;
        complete(response_ok_nodata);
        vio::events = 1;
        assert(gpu.mode_count() == 8);
        assert(gpu.flush(0, 0, 10, 10).code() == StatusCode::would_block);
        assert(posted == start + 1 && command() == resource_flush && clock_reads == polls);
        assert(gpu.flush(0, 0, 10, 10).code() == StatusCode::would_block && posted == start + 1);
        complete(response_ok_nodata);
        assert(gpu.flush(0, 0, 10, 10) && posted == acknowledged && clock_reads == polls);
        if (frame != 2)
        {
            assert(gpu.flush(0, 0, 10, 10).code() == StatusCode::would_block && clock_reads == polls);
        }
    }
    // Changing content must still reach the host, without crediting a stale frame.
    gpu.framebuffer()[0] = 41;
    assert(!gpu.flush(0, 0, 10, 10));
    complete(response_ok_nodata);
    gpu.framebuffer()[0] = 42;
    assert(!gpu.flush(0, 0, 10, 10) && command() == resource_flush);
    complete(response_ok_nodata);
    assert(!gpu.flush(0, 0, 10, 10) && command() == transfer_to_host_2d);
    // A blank of the same dimensions must not acknowledge the old pixels.
    complete(response_ok_nodata);
    gpu.framebuffer()[0] = 0;
    assert(!gpu.flush(0, 0, 10, 10) && command() == transfer_to_host_2d);
    complete(0);
    assert(!gpu.flush(0, 0, 10, 10) && command() == transfer_to_host_2d);
    complete(response_ok_nodata);
    assert(!gpu.flush(0, 0, 10, 10) && command() == resource_flush);
    complete(response_ok_nodata);
    assert(gpu.flush(0, 0, 10, 10));
    assert(!gpu.deactivate());
    complete(response_ok_nodata);
    assert(gpu.deactivate());
    assert(!gpu.activate());
    complete(response_ok_nodata);
    assert(gpu.flush(0, 0, 1024, 768) && gpu.activate() && clock_reads == polls);
    assert(gpu.mode_count() == 8 && !vio::events && command() == get_display_info);
    complete(response_ok_display_info);
    assert(gpu.mode_count() == 8 && posted == acknowledged);
    stall = false;
    assert(gpu.flush(0, 0, 10, 10) && clock_reads > polls);
    auto* old = gpu.framebuffer();
    host_width = 1700;
    host_height = 950;
    vio::events = 3;
    rejected = get_display_info;
    assert(gpu.mode_count() == 8 && vio::events == 2 && !host_size.suggestion);
    rejected = 0;
    assert(gpu.mode_count() == 8 && host_size.suggestion == 6 && gpu.framebuffer() == old && gpu.active_mode() == 2);
    ModuleFile file{};
    u64 pos{};
    u32 hint{};
    assert(host_size.read(file, {}, reinterpret_cast<uptr>(&hint), 4, pos) == 4 && hint == 6);
    host_width = 640;
    host_height = 480;
    delayed = get_display_info;
    vio::events = 1;
    assert(gpu.mode_count() == 8 && command() == get_display_info);
    reported_length = sizeof(Header);
    complete(response_ok_display_info);
    assert(gpu.mode_count() == 8 && host_size.suggestion == 6);
    delayed = 0;
    assert(gpu.mode_count() == 8 && !host_size.suggestion);
    vio::events = 1;
    assert(gpu.mode_count() == 8 && !host_size.suggestion && !vio::events);
    const auto idle = posted;
    assert(gpu.mode_count() == 8 && posted == idle);
    for (auto type : {resource_create_2d, resource_attach_backing, set_scanout})
    {
        rejected = type;
        const auto before = unrefs;
        assert(!gpu.set_mode(7));
        assert(unrefs == before + (type != resource_create_2d));
        assert(gpu.framebuffer() == old && gpu.active_mode() == 2 && live == 1024 * 768 * 4);
    }
    rejected = 0;
    for (auto type : {resource_create_2d, resource_attach_backing, set_scanout, resource_unref})
    {
        delayed = type;
        const auto scans = scanouts;
        const auto before = unrefs;
        const bool committed = type == resource_unref;
        assert(gpu.set_mode(7).ok() == committed);
        assert(live == (1024 * 768 + 1920 * 1080) * 4);
        assert(!gpu.set_mode(0));
        assert(gpu.flush(0, 0, 10, 10).code() == StatusCode::would_block);
        complete(response_ok_nodata);
        delayed = 0;
        assert(gpu.flush(0, 0, 10, 10));
        assert(unrefs == before + 1 && live == gpu.mode().pitch * gpu.mode().height);
        if (type == set_scanout)
        {
            assert(scanouts == scans + 2);
        }
        assert(gpu.set_mode(2));
    }
    delayed = get_display_info;
    vio::events = 1;
    assert(gpu.mode_count() == 8);
    assert(gpu.flush(0, 0, 1, 1).code() == StatusCode::would_block);
    complete(response_ok_display_info);
    delayed = 0;
    assert(gpu.flush(0, 0, 1, 1));

    delayed = resource_unref;
    assert(gpu.set_mode(1));
    assert(gpu.deactivate().code() == StatusCode::would_block);
    complete(response_ok_nodata);
    delayed = 0;
    assert(gpu.deactivate() && gpu.activate() && gpu.set_mode(2));
    old = gpu.framebuffer();
    deny_map = true;
    assert(!gpu.set_mode(7) && live == 1024 * 768 * 4);
    deny_map = false;
    limit = 4000000;
    assert(!gpu.set_mode(7) && gpu.framebuffer() == old);
    limit = 9000000;
    rejected = resource_unref;
    assert(gpu.set_mode(7) && gpu.mode().width == 1920 && live == (1024 * 768 + 1920 * 1080) * 4);
    assert(!gpu.set_mode(0) && gpu.active_mode() == 7);
    rejected = 0;
    for (usize i = 0; i < 8; ++i)
    {
        assert(gpu.set_mode(i));
        assert(live == gpu.mode().pitch * gpu.mode().height && !gpu.framebuffer()[0]);
    }
    assert(gpu.deactivate());
    for (bool broken_clock : {false, true})
    {
        clock_failed = broken_clock;
        stall = true;
        const auto status = gpu.flush(1, 2, 3, 4);
        assert(status.code() == StatusCode::would_block);
        clock_failed = false;
        memory_->response[0] = std::byte{42};
        Memory saved;
        std::memcpy(&saved, memory_.operator->(), sizeof(saved));
        assert(!gpu.deactivate());
        assert(!gpu.flush(0, 0, 10, 10));
        assert(!std::memcmp(&saved, memory_.operator->(), sizeof(saved)));

        // The late success cannot satisfy the next transfer, which is refused.
        complete(response_ok_nodata);
        stall = false;
        refuse = true;
        assert(!gpu.flush(0, 0, 10, 10));
        refuse = false;
        assert(gpu.flush(0, 0, 10, 10));
        assert(posted == acknowledged);

        assert(gpu.activate());
        stall = true;
        assert(!gpu.deactivate());
        assert(!gpu.deactivate());
        complete(response_ok_nodata);
        stall = false;
        assert(gpu.deactivate());
        assert(posted == acknowledged);
    }

    delayed = resource_unref;
    assert(gpu.set_mode(1));
    vio::delay = 100;
    const auto both = live;
    assert(!gpu.reset() && both == live && live == (1920 * 1080 + 800 * 600) * 4);
    vio::delay = vio::reset_reads + 2;
    assert(gpu.reset() && !live && vio::reset_reads > vio::delay);
    delayed = 0;
    for (auto mode : {Mode{1920, 1080}, Mode{1366, 768}, Mode{1280, 800}, Mode{1600, 900}, Mode{1280, 720}})
    {
        host_width = mode.width;
        host_height = mode.height;
        posted = acknowledged = 0;
        VirtioGpu other;
        assert(other.initialize({}) && other.mode().width == host_width && other.mode().height == host_height);
        assert(other.reset() && !live);
    }
    posted = acknowledged = 0;
    rejected = get_display_info;
    VirtioGpu missing;
    assert(missing.initialize({}) && missing.active_mode() == 2);
    assert(missing.reset() && !live);
    rejected = 0;
    host_width = 1920;
    host_height = 1080;
    for (usize cap : {3200000, 0})
    {
        limit = cap;
        posted = acknowledged = 0;
        VirtioGpu other;
        if (cap)
        {
            assert(other.initialize({}) && other.active_mode() == 2);
        }
        else
        {
            assert(!other.initialize({}));
        }
        assert(other.reset() && !live);
    }
    posted = acknowledged = 0;
    limit = 9000000;
    VirtioGpu clean;
    assert(clean.initialize({}) && clean.activate());
    assert(clean.shutdown(ModuleShutdownPhase::stop) && vio::pinned);
    assert(clean.deactivate() && !clean.activate() && clean.reset() && !vio::pinned);
}
