// Exercise the controller's programmed DMA addresses, stream registers and fences.
#include "drivers/pci/pci.hpp"
#include "drivers/virtio/io.hpp"
#include "module_shutdown_model.hpp"
#include "xhci_pin.hpp"

#include <cstring>

namespace
{
using namespace ok;
alignas(128) u8 registers[1024]{};
unsigned charges{}, publications{}, answered{};
bool master{}, stuck{}, wrong_source{}, stall{};
u64 now{};

template <class T>
T reg(usize offset)
{
    T v;
    std::memcpy(&v, registers + offset, sizeof(v));
    return os::drivers::virtio::little(v);
}

template <class T>
void store(usize offset, T value)
{
    value = os::drivers::virtio::little(value);
    std::memcpy(registers + offset, &value, sizeof(value));
}

void respond(u16 wp)
{
    // The controller answers RINTCNT commands, then waits for the flag to be cleared.
    if (!master || stall || !(registers[0x4c] & 2) || answered == reg<u16>(0x5a))
    {
        return;
    }
    const auto* corb = reinterpret_cast<u32*>(reg<u64>(0x40));
    auto* rirb = reinterpret_cast<u8*>(reg<u64>(0x50));
    const auto cmd = os::drivers::virtio::little(corb[wp]);
    const auto id = cmd >> 20;
    assert(id <= 6);
    u32 result = 0;
    switch (cmd & 0xfffff)
    {
        case 0xf0004:
            result = id ? 0x20005 : 0x10001;
            break;
        case 0xf0005:
            result = 1;
            break;
        case 0xf0009:
        {
            constexpr u32 answers[]{0, 0, 5, 0x400100, 0x400100, 0x100101, 0x400000};
            result = answers[id];
            break;
        }
        case 0xf000a:
            result = 0x20040;
            break;
        case 0xf000b:
            result = 1;
            break;
        case 0xf000c:
            result = id == 6 ? 32 : id == 4 ? 28 : 16;
            break;
        case 0xf000e:
            result = 1;
            break;
        case 0xf0012:
            result = 0x80004040;
            break;
        case 0xf0200:
            result = id == 5 ? 6 : 2;
            break;
        case 0xf1c00:
            result = id == 6 ? 0x80a00000 : id == 3 ? 0x80100000 : 0x200000;
            break;
        case 0xf0900:
            result = 0x80000000;
            break;
    }
    u32 answer[2]{os::drivers::virtio::little(result), os::drivers::virtio::little(wrong_source ? 1u : 0u)};
    std::memcpy(rirb + 8 * wp, answer, 8);
    store(0x58, wp);
    assert(!reg<u32>(0x20));
    if (++answered == reg<u16>(0x5a) && (registers[0x5c] & 1))
    {
        registers[0x5d] |= 1;
    }
}
} // namespace

namespace os::drivers::virtio
{
template <>
void write<ok::u32>(uptr ptr, ok::u32 value)
{
    auto offset = ptr - reinterpret_cast<uptr>(registers);
    if (offset == 8 && !(value & 1))
    {
        answered = 0;
    }
    if (offset != 8 || !stuck)
    {
        store(offset, value);
    }
}

template <>
void write<ok::u16>(uptr ptr, ok::u16 value)
{
    auto offset = ptr - reinterpret_cast<uptr>(registers);
    store(offset, value);
    if (offset == 0x48)
    {
        respond(value);
    }
}

template <>
void write<ok::u8>(uptr ptr, ok::u8 value)
{
    auto offset = ptr - reinterpret_cast<uptr>(registers);
    if (offset == 0x5d || offset == 0x83 || offset == 0xa3)
    {
        if (offset == 0x5d && (registers[offset] & value & 1))
        {
            answered = 0;
        }
        registers[offset] &= ~value;
    }
    else
    {
        store(offset, value);
    }
}
} // namespace os::drivers::virtio

namespace os::drivers::pci
{
struct HdaPci
{
    bool claimed{};

    ok::Status find_class(u8 a, u8 b, u8 c, usize index)
    {
        assert(a == 4 && b == 3 && !c && !index);
        return {};
    }

    template <class Probe>
    ok::Status configure_bars(Probe p)
    {
        claimed = true;
        return p();
    }

    uptr bar(u8) const
    {
        return reinterpret_cast<uptr>(registers);
    }

    u32 bar_size(u8) const
    {
        return sizeof(registers);
    }

    ok::Status command(u16 v)
    {
        assert(v == 0x406 && charges);
        master = true;
        return {};
    }

    u32 config32(u16 offset) const
    {
        return offset == 4 ? 0x406 : 0x04030000;
    }

    ok::Status disable()
    {
        master = false;
        return {};
    }

    ok::Status disable_bus_master()
    {
        return disable();
    }

    bool pending_window() const
    {
        return claimed;
    }

    ok::Status restore_window()
    {
        assert(!master);
        claimed = false;
        return {};
    }
};
} // namespace os::drivers::pci

#define Function HdaPci
#include "drivers/audio/intel_hda.cpp"
#undef Function

namespace ok
{
namespace hda = os::drivers::hda;
hda::Memory dma;

Status arch::initialize_clock()
{
    return {};
}

Result<u64> arch::monotonic_nanoseconds()
{
    return now += 100000;
}

Result<DmaCoherentBuffer> native_module_dma_allocate_coherent(const NativeModuleContext&, usize n, u64 mask)
{
    assert(!charges && n == sizeof(dma) && mask == ~u64{});
    ++charges;
    return DmaCoherentBuffer{&dma, reinterpret_cast<uptr>(&dma), {}, n};
}

Status native_module_dma_free_coherent(const DmaCoherentBuffer& b)
{
    assert(!master && charges && b.cpu == &dma);
    --charges;
    return {};
}

Status native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass kind,
    std::string_view name,
    std::string_view interface,
    void* object
)
{
    assert(master && object);
    if (kind == ModuleDeviceClass::audio)
    {
        assert(name == "intel-hda0" && interface == audio::playback_interface);
    }
    else
    {
        assert(name == "hda-controls" && interface == os::drivers::sound::controls_interface);
    }
    ++publications;
    return {};
}

Status native_module_withdraw_device(const NativeModuleContext&, std::string_view)
{
    assert(publications);
    --publications;
    return {};
}
} // namespace ok

int main()
{
    using namespace ok;
    using enum ModuleShutdownPhase;
    NativeModuleContext context{};
    store(0, u16{0x1101});
    store(14, u16{1});
    for (int fault = 0; fault < 2; ++fault)
    {
        hda::Controller broken;
        wrong_source = fault == 0;
        stall = fault == 1;
        assert(!broken.load(context) && !master && !charges && !pins && !publications);
    }
    wrong_source = stall = false;
    auto& output = hda::controller;
    assert(hda::init(context) && publications == 2 && master && registered_shutdown(capability));
    assert(output.configure(audio::playback_format) && output.select("speaker"));
    assert(!output.select("bogus") && output.volume(60, false) && !output.volume(101, true));
    assert(reg<u16>(0xb2) == 17 && reg<u32>(0xa8) == hda::cycle_bytes);
    assert(reg<u64>(0xb8) == reinterpret_cast<uptr>(dma.streams[0].list));
    std::byte samples[audio::period_bytes]{std::byte{72}};
    for (u32 i = 0; i < 5; ++i)
    {
        assert(output.submit({1, i + 1}, samples));
    }
    assert(output.start() && output.capture(true) && reg<u8>(0xa0) == 2 && reg<u8>(0x80) == 2);
    assert(dma.streams[0].periods[0][0] == samples[0]);
    dma.streams[1].periods[0][0] = std::byte{53};
    store(0x84, audio::period_bytes);
    assert(output.read(samples).value() == audio::period_bytes && samples[0] == std::byte{53});
    assert(output.capture(false) && !reg<u8>(0x80));
    audio::Completion done[6]{};
    store(0xa4, audio::period_bytes * 2);
    assert(output.reap(done).value() == 2 && done[1].token.serial == 2);
    assert(output.position().completed == 1920 && !output.stop(false));
    store(0xa4, hda::cycle_bytes + 1);
    assert(!output.reap(done));
    assert(output.stop(true) && output.position().flags == audio::position_uncertain);
    assert(registered_shutdown(preflight));
    stuck = true;
    assert(!registered_shutdown(stop) && charges == 1 && !master);
    stuck = false;
    assert(registered_shutdown(stop) && !charges);
    assert(output.unload() && !publications);
}
