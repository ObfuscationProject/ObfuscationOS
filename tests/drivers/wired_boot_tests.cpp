#define OS_WIRED_NICS "all"
#define OK_ENABLE_TEST_POINTS
#include "modules/boot/driver_modules.cpp"

#include <cassert>

namespace
{
alignas(os::drivers::EthernetDriver) std::byte nic{};
alignas(os::drivers::BlockDriver) std::byte disk{};
ok::u32 loads{};
bool live{}, held{}, defunct{};
} // namespace

namespace ok
{
NativeModuleLoader& native_module_loader()
{
    static NativeModuleLoader loader;
    return loader;
}

Result<NativeModuleContext> NativeModuleLoader::load_file(std::string_view path)
{
    assert(!live && path == "/lib/modules/igb.okmod");
    assert(charges_.charge(2));
    live = true;
    return NativeModuleContext{0, ++loads};
}

Status NativeModuleLoader::unload(std::string_view name)
{
    assert(live && name == "igb");
    if (held)
    {
        return Status::busy();
    }
    assert(charges_.uncharge(2));
    live = false;
    return {};
}

Result<NativeModuleInfo> NativeModuleLoader::info(std::string_view name) const
{
    const bool block = name == "virtio-blk";
    if (!block && (!live || name != "igb"))
    {
        return Status::not_found();
    }
    NativeModuleInfo owner;
    assert(owner.name.assign(name));
    owner.state = !block && defunct ? NativeModuleState::defunct : NativeModuleState::live;
    owner.base = reinterpret_cast<uptr>(block ? &disk : &nic);
    owner.bytes = owner.devices = 1;
    owner.references = block || held;
    return owner;
}

Result<ModuleDeviceRef> NativeModuleLoader::acquire_device(
    ModuleDeviceClass kind,
    std::string_view name,
    std::string_view interface
)
{
    assert(live && !held && kind == ModuleDeviceClass::network);
    assert(name == "igb0" && interface == os::drivers::ethernet_interface);
    held = true;
    return ModuleDeviceRef{0, loads, &nic};
}
} // namespace ok

int main()
{
    using namespace os::boot;
    network = os::drivers::wired::names(os::drivers::wired::Family::igb);
    assert(load_driver_module(network.module));
    assert(cycle_module(network.module) && loads == 2);
    auto reference = acquire_ethernet_driver();
    assert(reference && reference.value() == ethernet_driver() && held);
    assert(acquire_ethernet_driver().value() == reference.value() && loads == 2);
    assert(cycle_module(network.module).code() == ok::StatusCode::busy);

    entropy_slot.remember_absence(ok::Status::not_found());
    usb_host_slot.remember_absence(ok::Status::not_found());
    block_slot.driver = reinterpret_cast<os::drivers::BlockDriver*>(&disk);
    block_slot.reference = {1, 1, &disk};
    block_slot.status = {};
    block_slot.attempted = block_slot.loaded = true;
    assert(shutdown_driver_inventory());
    defunct = true;
    assert(!shutdown_driver_inventory());
    assert(load_driver_module(network.module).code() == ok::StatusCode::busy);
    defunct = false;
    network = fallback;
    assert(!shutdown_driver_inventory());
}
