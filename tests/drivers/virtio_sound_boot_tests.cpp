// The kernel's early audio service pass runs before the boot filesystem hook.
#define OS_AUDIO_PLAYBACK 1
#include "modules/boot/driver_modules.cpp"

#include <cassert>
#include <string>

namespace
{
std::string output;
ok::Status load_status, attach, node;
unsigned attached, started;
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
    return Status::not_found("unloaded");
}

Result<NativeModuleContext> NativeModuleLoader::load_file(std::string_view path)
{
    assert(path == "/lib/modules/virtio-snd.okmod");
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
    return node;
}
} // namespace ok

int main()
{
    for (auto error : {ok::Status::not_found("device"), ok::Status::unsupported("format"), ok::Status::io_error()})
    {
        load_status = error;
        os::boot::attach_playback();
        assert(!attached && !started);
    }
    assert(output.find("state=absent") != std::string::npos && output.find("state=failed") != std::string::npos);
    load_status = {};
    attach = ok::Status::io_error();
    os::boot::attach_playback();
    assert(attached == 1 && !started);
    attach = {};
    node = ok::Status::io_error();
    os::boot::attach_playback();
    assert(started == 1 && output.find("/dev/audio0") == std::string::npos);
    node = {};
    os::boot::attach_playback();
    assert(started == 2 && output.ends_with("OK_AUDIO device=virtio-snd0 node=/dev/audio0\n"));
}
