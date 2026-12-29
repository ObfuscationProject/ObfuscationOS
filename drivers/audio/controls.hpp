#pragma once
#include <ok/audio/device.hpp>

namespace os::drivers::sound
{
inline constexpr std::string_view controls_interface{"os.audio.controls.v1"};

class Controls
{
public:
    // Capture is opt-in. Frames use the playback service's stereo s16le layout.
    virtual ok::Status capture(bool enable) = 0;
    virtual ok::Result<ok::usize> read(std::span<std::byte> out) = 0;
    virtual ok::Status volume(ok::u8 percent, bool mute) = 0;
    virtual ok::Status select(std::string_view output) = 0;

protected:
    ~Controls() = default;
};
} // namespace os::drivers::sound
