#include "virtio_sound.hpp"

namespace
{
os::drivers::sound::Playback<os::drivers::virtio::Transport> device;

ok::Status init(ok::NativeModuleContext& context)
{
    return device.load(context);
}

ok::Status exit(ok::NativeModuleContext&)
{
    return device.unload();
}
} // namespace

OK_NATIVE_MODULE("virtio-snd", "1", init, exit);
