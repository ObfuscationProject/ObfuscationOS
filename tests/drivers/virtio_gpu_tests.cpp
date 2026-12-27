// Exercise the driver's real control queue with a delayed device.
#include <ok/core/module_abi.hpp>
#include <ok/display/device.hpp>
#include "../../drivers/virtio/transport.hpp"

#include <cassert>
#include <cstring>

namespace os::drivers::virtio
{
struct TestTransport
{
    u8 status() const
    {
        return status_driver_ok;
    }

    void status(u8)
    {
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
bool stall, refuse, clock_failed;

void complete(u32 type)
{
    auto& used = memory_.control.used;
    const auto answer = header(type);
    std::memcpy(memory_.response.data(), &answer, sizeof(answer));
    used.ring[acknowledged % queue_size] = {0, vio::little(u32{sizeof(answer)})};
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
    return Status::success();
}

Status native_module_withdraw_device(const NativeModuleContext&, std::string_view)
{
    return Status::success();
}
} // namespace ok

int main()
{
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
