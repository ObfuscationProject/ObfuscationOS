// The kernel registers the node once, after the distribution boot hooks.
#define OS_AUDIO_PLAYBACK 1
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
    os::boot::attach_playback();
    assert(attached == 1 && !started);
    attach = {};
    os::boot::attach_playback();
    assert(attached == 2 && !started);
    assert(output.ends_with("OK_AUDIO device=virtio-snd0 attached=pass\n"));
}
