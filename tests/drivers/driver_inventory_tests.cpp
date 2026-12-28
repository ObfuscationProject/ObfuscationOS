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
} // namespace

int main()
{
    using namespace ok;
    using namespace os::boot;
    unused_output();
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
