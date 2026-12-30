// The boot slot and the loader's public snapshot, with no module operations.
#include "modules/boot/driver_modules.cpp"

#include <cassert>

namespace
{
struct Output final : ok::audio::PlaybackDevice
{
    std::array<ok::Status, 2> answers{};
    unsigned resets{};

    ok::audio::Format capabilities() const override
    {
        return {};
    }

    ok::Status configure(ok::audio::Format) override
    {
        return {};
    }

    ok::Status submit(ok::audio::Token, std::span<const std::byte>) override
    {
        return {};
    }

    ok::Status start() override
    {
        return {};
    }

    ok::Result<ok::u32> reap(std::span<ok::audio::Completion>) override
    {
        return 0U;
    }

    ok::audio::Position position() const override
    {
        return {};
    }

    ok::Status stop(bool) override
    {
        return {};
    }

    ok::Status reset() override
    {
        return answers[resets++];
    }
};

// Nobody plays on it, and the shutdown verdict still knows whether it stopped.
void unused_output()
{
    using namespace os::boot;
    stop_unused_playback();
    assert(unused_playback_status());
    Output output;
    unused_playback = &output;
    output.answers = {ok::Status::busy(), ok::Status{}};
    stop_unused_playback();
    assert(output.resets == 2 && unused_playback_status());
    output.resets = 0;
    output.answers = {ok::Status::io_error(), ok::Status{}};
    stop_unused_playback();
    assert(output.resets == 1 && unused_playback_status().code() == ok::StatusCode::io_error);
    unused_playback = nullptr;
    playback_stop = {};
}

// The seat's poll holds the host gate for the first `busy` requests.
struct UsbPublication final
    : os::drivers::BlockDriver
    , ok::driver::BlockDevice
    , os::drivers::Medium
{
    ok::u32 sector{512};
    unsigned busy{}, requests{}, stops{}, opened{};
    ok::Status verdict{}, terminal{};

    std::string_view model() const override
    {
        return "Acme Stick 7 SN41";
    }

    os::drivers::Medium* medium() override
    {
        return this;
    }

    ok::Status check() override
    {
        return gate();
    }

    ok::Status reopen() override
    {
        ++opened;
        return gate();
    }

    ok::Status gate()
    {
        ++requests;
        if (!busy)
        {
            return terminal;
        }
        --busy;
        return busy % 2 ? ok::Status::would_block() : ok::Status::busy();
    }

    ok::driver::BlockDevice& device() override
    {
        return *this;
    }

    ok::driver::BlockGeometry geometry() const override
    {
        return {64, sector, true};
    }

    ok::Status read_blocks(ok::u64, std::span<std::byte>) override
    {
        return gate();
    }

    ok::Status write_blocks(ok::u64, std::span<const std::byte>) override
    {
        return gate();
    }

    ok::Status flush() override
    {
        return gate();
    }

    ok::Status shutdown_capability() const override
    {
        return verdict;
    }

    ok::Status preflight_shutdown() const override
    {
        return {};
    }

    ok::Status stop_shutdown() override
    {
        ++stops;
        return gate();
    }
};

// A second controller with a broken data disk.
struct Broken final : os::drivers::DiskDriver
{
    unsigned asked{}, stops{};

    ok::Status activate(ok::u32) override
    {
        return {};
    }

    std::span<const os::drivers::Disk> disks() const override
    {
        return {};
    }

    ok::Status shutdown_capability() override
    {
        return preflight_shutdown();
    }

    ok::Status preflight_shutdown() override
    {
        ++asked;
        return ok::Status::busy();
    }

    ok::Status stop_shutdown() override
    {
        ++stops;
        return ok::Status::fault();
    }
};

UsbPublication usb_media[2];
ok::u64 clock_now{1};
namespace usb = os::drivers::usb;

struct Host final : usb::Host
{
    unsigned refused{3};
    bool held{};

    bool enter() override
    {
        assert(!held);
        if (refused)
        {
            --refused;
            return false;
        }
        return held = true;
    }

    void leave() override
    {
        assert(held);
        held = false;
    }

    os::drivers::BlockDriver* storage(ok::usize slot) override
    {
        assert(held);
        return slot < 2 ? &usb_media[slot] : nullptr;
    }

    ok::Status service() override
    {
        return {};
    }

    ok::u64 generation() const override
    {
        return 1;
    }

    bool connected_port(ok::u8) const override
    {
        return true;
    }

    bool returning(ok::u8) const override
    {
        return false;
    }

    void discard(ok::usize, DiscardReason) override
    {
        assert(false);
    }

    ok::usize device_count() const override
    {
        return 2;
    }

    const usb::DeviceInfo* device(ok::usize) const override
    {
        return nullptr;
    }

    ok::Status control(ok::usize, const usb::Setup&, std::span<ok::u8>) override
    {
        return {};
    }

    ok::Status start_interrupt(ok::usize) override
    {
        return {};
    }

    ok::Result<ok::usize> interrupt(ok::usize, std::span<ok::u8>) override
    {
        return ok::usize{};
    }
};

void usb_catalog()
{
    using namespace os::boot;
    usb_media[1].sector = 4096;
    DiskCatalog catalog{};
    static_assert(catalog.entries.size() >= 2 + 2 * 16 + 4);
    Host host;
    usb_host_slot.driver = &host;
    usb_host_slot.reference = {0, 1, &host};
    append_usb_disks(catalog);
    assert(!host.held && !host.refused);
    // The bridge reserves the other slots, even one with incompatible sectors.
    assert(catalog.count == usb::disk_slots && catalog.entries[0].name == "usb0");
    assert(!catalog.entries[1].device->geometry().block_count);
    assert(catalog.entries[0].source == "usb" && catalog.entries[0].removable);
    assert(catalog.entries[0].model.starts_with("Acme Stick 7 SN41"));
    auto& disk = *catalog.entries[0].device;
    usb_media[0].busy = 3;
    assert(disk.flush() && usb_media[0].requests == 4);
    usb_media[0].busy = 31'000;
    assert(disk.flush() && usb_media[0].requests == 31'005);
    usb_media[0].terminal = ok::Status::io_error();
    usb_media[0].busy = 2;
    assert(disk.flush().code() == ok::StatusCode::io_error && usb_media[0].requests == 31'008);
    usb_media[0].terminal = {};
    // The seat's poll can hold the gate here too.
    usb_media[0].busy = 2;
    assert(catalog.entries[0].medium->check() && !usb_media[0].busy);
    usb_media[0].busy = 2;
    assert(catalog.entries[0].medium->reopen() && usb_media[0].opened == 3);
    disks = catalog;
    disks.entries[1] = {&usb_media[1], "vda", "virtio", 512};
    disks.count = 2;
    disks.root = &disk;
    assert(block_driver() && block_driver()->stop_shutdown() && usb_media[0].stops == 1);
    // A data disk's last flush cannot stop the root's seal, but the verdict
    // after the seal has it.
    disks.selected = 1;
    assert(block_devices.stop_shutdown() && usb_media[0].stops == 1);
    usb_media[0].verdict = ok::Status::io_error();
    assert(block_devices.shutdown_capability() && block_devices.preflight_shutdown());
    assert(block_devices.stop_shutdown().code() == ok::StatusCode::io_error && usb_media[0].stops == 1);
    usb_media[0].verdict = {};
    Broken broken;
    storage_slots[0].driver = &broken;
    disks.selected = 0;
    assert(block_devices.shutdown_capability() && block_devices.preflight_shutdown() && !broken.asked);
    assert(!block_devices.stop_shutdown() && broken.stops == 1 && usb_media[0].stops == 2);
    storage_slots[0] = {};
    disks = {};
    usb_disks = {};
    usb_host_slot = {};
}
} // namespace

namespace ok
{
Result<u64> arch::monotonic_nanoseconds()
{
    return clock_now += 1'000'000;
}

} // namespace ok

int main()
{
    using namespace ok;
    using namespace os::boot;
    unused_output();
    usb_catalog();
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
