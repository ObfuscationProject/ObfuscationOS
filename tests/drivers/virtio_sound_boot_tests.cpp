// The kernel registers the node once, after the distribution boot hooks.
#include <ok/audio/node.hpp>
#include "modules/boot/driver_modules.cpp"

#include <cassert>
#include <string>

namespace
{
std::string output;
ok::Status load_status, attach;
unsigned attached, started, loads;
ok::NativeModuleState resident{};

struct Output final : ok::audio::PlaybackDevice
{
    ok::Status answers[2]{};
    unsigned resets{};

    ok::audio::Format capabilities() const override
    {
        return {};
    }

    ok::Status configure(ok::audio::Format) override
    {
        return ok::Status::unsupported("model");
    }

    ok::Status submit(ok::audio::Token, std::span<const std::byte>) override
    {
        return ok::Status::unsupported("model");
    }

    ok::Status start() override
    {
        return ok::Status::unsupported("model");
    }

    ok::Result<ok::u32> reap(std::span<ok::audio::Completion>) override
    {
        return ok::u32{};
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
        assert(resets < 2);
        return answers[resets++];
    }
} device;

ok::Status acquired;
} // namespace

extern "C" void ok_platform_console_write_char(char c)
{
    output += c;
}

namespace ok
{
NativeModuleLoader& native_module_loader()
{
    static NativeModuleLoader loader;
    return loader;
}

Result<NativeModuleInfo> NativeModuleLoader::info(std::string_view name) const
{
    assert(name == "virtio-snd");
    if (resident == NativeModuleState::empty)
    {
        return Status::not_found("unloaded");
    }
    NativeModuleInfo info{};
    info.state = resident;
    return info;
}

Result<NativeModuleContext> NativeModuleLoader::load_file(std::string_view path)
{
    assert(path == "/lib/modules/virtio-snd.okmod");
    ++loads;
    if (!load_status)
    {
        return load_status;
    }
    return NativeModuleContext{};
}

Result<ModuleDeviceRef> NativeModuleLoader::acquire_device(
    ModuleDeviceClass device_class,
    std::string_view name,
    std::string_view interface
)
{
    assert(device_class == ModuleDeviceClass::audio && name == "virtio-snd0");
    assert(interface == audio::playback_interface && attached && !attach);
    if (!acquired)
    {
        return acquired;
    }
    ModuleDeviceRef found{};
    found.object = static_cast<audio::PlaybackDevice*>(&device);
    return found;
}

Status audio::attach_module_playback(std::string_view name)
{
    assert(name == "virtio-snd0");
    ++attached;
    return attach;
}

Status audio::start_service()
{
    assert(attached && attach);
    ++started;
    return {};
}
} // namespace ok

int main()
{
    using State = ok::NativeModuleState;
    for (auto state : {State::defunct, State::initializing, State::exiting})
    {
        resident = state;
        output.clear();
        os::boot::attach_playback();
        assert(!loads && !attached && output == "OK_DRIVER_MODULE name=virtio-snd state=failed\n");
    }
    resident = State::live;
    assert(os::boot::load_driver_module("virtio-snd") && !loads);
    resident = State::empty;
    for (auto error : {ok::Status::not_found("device"), ok::Status::unsupported("format"), ok::Status::io_error()})
    {
        output.clear();
        load_status = error;
        os::boot::attach_playback();
        assert(!attached && !started && output == "OK_DRIVER_MODULE name=virtio-snd state=failed\n");
    }
    output.clear();
    load_status = ok::Status::no_device();
    os::boot::attach_playback();
    assert(!attached && output == "OK_DRIVER_MODULE name=virtio-snd state=absent\n");
    load_status = {};
    attach = ok::Status::io_error();
    os::boot::stop_unused_playback();
    assert(!device.resets && os::boot::unused_playback_status());
    // The service refused the output: it is stopped at shutdown, twice when
    // its interrupt was busy, and the verdict is the last answer.
    acquired = ok::Status::not_found("gone");
    os::boot::attach_playback();
    assert(attached == 1 && !started && !os::boot::unused_playback_status());
    acquired = {};
    os::boot::attach_playback();
    assert(attached == 2 && !started && !device.resets);
    device.answers[0] = ok::Status::io_error();
    os::boot::stop_unused_playback();
    assert(device.resets == 1 && os::boot::unused_playback_status().code() == ok::StatusCode::io_error);
    device.resets = 0;
    device.answers[0] = ok::Status::busy("interrupt");
    os::boot::stop_unused_playback();
    assert(device.resets == 2 && os::boot::unused_playback_status());
    attach = {};
    os::boot::attach_playback();
    assert(attached == 3 && !started);
    assert(output.ends_with("OK_AUDIO device=virtio-snd0 attached=pass\n"));
}
