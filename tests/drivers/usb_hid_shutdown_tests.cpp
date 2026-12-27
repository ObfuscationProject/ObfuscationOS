#include "drivers/usb/usb_hid.cpp"
#include "module_shutdown_model.hpp"

namespace
{
struct ModelHost final : usb::Host
{
    usb::DeviceInfo keyboard{.interface_class = 3, .interface_subclass = 1, .interface_protocol = 1, .endpoint = 0x81};
    bool stopped{}, missing{};
    unsigned polls{};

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

    Result<usize> interrupt(usize, std::span<u8>) override
    {
        assert(!stopped);
        ++polls;
        return usize{};
    }
};
} // namespace

ok::Status ok::native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass,
    std::string_view,
    std::string_view,
    void*
)
{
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
    assert(hid.bind(host));
    host.missing = true;
    assert(!registered_shutdown(capability));
    host.missing = false;
    assert(registered_shutdown(capability) && registered_shutdown(preflight));
    display::InputRecord out[1]{};
    assert(!devices[0].poll(out) && host.polls == 1);
    host.stopped = true;
    assert(registered_shutdown(stop) && !devices[0].poll(out) && host.polls == 1 && !hid.bind(host));
}
