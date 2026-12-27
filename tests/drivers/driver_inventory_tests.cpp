// The boot slot and the loader's public snapshot, with no module operations.
#include "modules/boot/driver_modules.cpp"

#include <cassert>

int main()
{
    using namespace ok;
    using namespace os::boot;
    DriverSlot<int> slot;
    constexpr auto name = "virtio-rng";
    const Result<NativeModuleInfo> missing = Status::not_found();
    assert(!check_usb_host(missing));
    remember_host_probe("xhci", Status::io_error());
    remember_host_probe("xhci", Status::not_found());
    assert(!check_usb_host(missing) && usb_host_slot.status.code() == StatusCode::io_error);
    usb_host_slot = {};
    remember_host_probe("xhci", Status::not_found());
    assert(check_usb_host(missing));
    assert(!slot.check(name, missing, true));
    slot.attempted = true;
    slot.status = Status::not_found();
    assert(slot.check(name, missing, true) && !slot.check(name, missing, false));
    slot.status = Status::fault();
    assert(!slot.check(name, missing, true));
    slot.loaded = true;
    slot.status = Status::not_found();
    int object{}, other{};
    NativeModuleInfo info;
    assert(info.name.assign(name));
    info.state = NativeModuleState::live;
    info.base = reinterpret_cast<uptr>(&object);
    info.bytes = sizeof(object);
    info.devices = info.references = 1;
    assert(!slot.check(name, info, true) && !slot.check(name, missing, true));
    slot.status = {};
    slot.driver = &object;
    assert(!slot.check(name, info, true));
    slot.reference = {1, 1, &object};
    assert(slot.check(name, info, true));
    slot.reference.object = &other;
    assert(!slot.check(name, info, true));
    slot.driver = &other;
    assert(!slot.check(name, info, true));
    slot.driver = &object;
    slot.reference.object = slot.driver;
    info.references = 0;
    assert(!slot.check(name, info, true));
    info.references = 1;
    info.state = NativeModuleState::defunct;
    assert(!slot.check(name, info, true));
}
