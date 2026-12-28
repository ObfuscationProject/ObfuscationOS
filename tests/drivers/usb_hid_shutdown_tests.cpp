#include "drivers/usb/usb_hid.cpp"
#include "module_shutdown_model.hpp"

ok::Result<ok::u64> ok::arch::monotonic_nanoseconds()
{
    return 1;
}

namespace
{
struct ModelHost final : usb::Host
{
    usb::DeviceInfo keyboard{
        .generation = 1,
        .port = 1,
        .interface_class = 3,
        .interface_subclass = 1,
        .interface_protocol = 1,
        .endpoint = 0x81
    };
    bool stopped{}, missing{};
    unsigned polls{}, passes{};
    bool stall{};

    Status service() override
    {
        assert(!stopped);
        assert(++passes < 2'000'000);
        return stall ? Status::would_block() : Status{};
    }

    u64 generation() const override
    {
        return 1;
    }

    bool returning(u8) const override
    {
        return false;
    }

    bool connected_port(u8) const override
    {
        return !missing;
    }

    void discard(usize, DiscardReason) override
    {
        assert(false);
    }

    usize device_count() const override
    {
        return 1;
    }

    const usb::DeviceInfo* device(usize index) const override
    {
        return missing || index ? nullptr : &keyboard;
    }

    Status control(usize, const usb::Setup&, std::span<u8>) override
    {
        return {};
    }

    Status start_interrupt(usize) override
    {
        return {};
    }

    Result<usize> interrupt(usize, std::span<u8> report) override
    {
        assert(!stopped);
        if (!polls++)
        {
            for (auto& byte : report)
            {
                byte = 0;
            }
            report[2] = 4;
            return usize{8};
        }
        return usize{};
    }
};
} // namespace

unsigned published{}, refuse_node{};

ok::Status ok::native_module_withdraw_device(const NativeModuleContext&, std::string_view name)
{
    assert(name == usb::input_devices[0] && published == 1);
    --published;
    return {};
}

ok::Status ok::native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass kind,
    std::string_view,
    std::string_view,
    void*
)
{
    if (kind == ModuleDeviceClass::input)
    {
        if (refuse_node == published + 1)
        {
            return Status::busy();
        }
        ++published;
    }
    return {};
}

int main()
{
    using enum ModuleShutdownPhase;
    NativeModuleContext context{};
    refuse_registration = true;
    assert(!init(context));
    refuse_registration = false;
    assert(init(context) && registered_shutdown && registered_shutdown(capability));
    ModelHost host;
#if defined(TEST_PARTIAL_HID)
    refuse_node = 2;
    assert(!hid.bind(host, 3) && !published);
    assert(registered_shutdown(stop));
    return 0;
#elif defined(TEST_BUSY_HID)
    host.stall = true;
    assert(!hid.bind(host, 3) && !published && host.passes);
    assert(registered_shutdown(stop));
    return 0;
#endif
    assert(hid.bind(host, 3));
    host.missing = true;
    assert(!registered_shutdown(capability));
    host.missing = false;
    assert(registered_shutdown(capability) && registered_shutdown(preflight));
    display::InputSample out[1]{};
    out[0].origin = display::InputOrigin::interrupt;
    assert(devices[0].poll(out) == 1 && out[0].record.code == 30 && out[0].origin == display::InputOrigin::poll);
    assert(
        devices[0].poll(out) == 1 && out[0].record.type == OK_INPUT_TYPE_SYN
        && out[0].origin == display::InputOrigin::poll
    );
    host.stopped = true;
    assert(
        registered_shutdown(stop) && registered_shutdown(stop) && !devices[0].poll(out) && host.polls == 3
        && !hid.bind(host, 3)
    );
}
