// Exercise the driver's real control queue with a delayed device.
#include <ok/core/module_abi.hpp>
#include <ok/core/module_services.hpp>
#include <ok/display/device.hpp>
#include "../../drivers/virtio/transport.hpp"

#include <cassert>
#include <cstring>

#include <sys/wait.h>
#include <unistd.h>

namespace os::drivers::virtio
{
unsigned reset_reads, delay, withdrawn;
bool resetting, publish_failed, pinned, no_memory;

struct TestTransport
{
    u8 state{11};

    u8 status() const
    {
        return resetting ? (++reset_reads > delay ? 0 : status_driver_ok) : state;
    }

    void status(u8 value)
    {
        resetting = value == 0;
        state = value;
    }

    ok::Status setup(u16, u16, void*, void*, void*)
    {
        return ok::Status::success();
    }

    void notify(u16);
    void acknowledge();
};

ok::Status discover(TestTransport&, u32, usize)
{
    return ok::Status::success();
}

ok::Status negotiate(TestTransport&)
{
    return ok::Status::success();
}
} // namespace os::drivers::virtio

#define Transport TestTransport
#include "../../drivers/display/virtio_gpu.cpp"
#undef Transport

namespace
{
u16 posted, acknowledged;
bool stall, refuse, clock_failed, frozen;
unsigned stationary;
u32 reported_length;

void complete(u32 type)
{
    auto& used = memory_.control.used;
    const auto answer = header(type);
    std::memcpy(memory_.response.data(), &answer, sizeof(answer));
    const u32 length = type == response_ok_display_info ? sizeof(DisplayInfo) : sizeof(answer);
    used.ring[acknowledged % queue_size] = {0, vio::little(reported_length ? reported_length : length)};
    used.index = vio::little(posted);
}
} // namespace

void vio::TestTransport::notify(u16)
{
    assert(posted == acknowledged);
    ++posted;
    assert(little(memory_.control.available.index) == posted);
    if (!stall)
    {
        const u32 expected = posted == 1 ? response_ok_display_info : response_ok_nodata;
        complete(refuse ? 0 : expected);
    }
}

void vio::TestTransport::acknowledge()
{
    assert(++acknowledged == posted);
}

namespace ok
{
Status arch::initialize_clock()
{
    return Status::success();
}

Result<u64> arch::monotonic_nanoseconds()
{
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

Result<void*> native_module_allocate(const NativeModuleContext&, usize size, AllocationContext)
{
    assert(!vio::pinned && size == 1);
    if (vio::no_memory)
    {
        return Status::fault("allocation failed");
    }
    vio::pinned = true;
    return &vio::pinned;
}

Status native_module_free(const NativeModuleContext&, void* pointer, usize size)
{
    assert(vio::pinned && pointer == &vio::pinned && size == 1);
    assert(!vio::resetting || vio::reset_reads > vio::delay);
    vio::pinned = false;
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
            vio::publish_failed = scenario == Failure::publish;
            vio::no_memory = scenario == Failure::allocation;
            if (scenario == Failure::unload)
            {
                assert(init(context) && !vio::pinned);
                vio::delay = 100;
                assert(!exit(context) && !vio::withdrawn);
                vio::delay = vio::reset_reads + 2;
                assert(exit(context) && vio::withdrawn == 1);
            }
            else
            {
                assert(!init(context));
                if (reported_length)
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
                assert(posted && vio::resetting && vio::reset_reads);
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
    assert(gpu.initialize());
    for (bool broken_clock : {false, true})
    {
        clock_failed = broken_clock;
        stall = true;
        assert(!gpu.flush(1, 2, 3, 4));
        clock_failed = false;
        memory_.response[0] = std::byte{42};
        Memory saved;
        std::memcpy(&saved, &memory_, sizeof(saved));
        assert(!gpu.deactivate());
        assert(!gpu.flush(0, 0, 10, 10));
        assert(!std::memcmp(&saved, &memory_, sizeof(saved)));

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
}
