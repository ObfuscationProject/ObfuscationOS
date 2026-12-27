#include <ok/core/module_services.hpp>
#include "drivers/pci/pci.hpp"
#include "module_shutdown_model.hpp"

#include <cstdlib>

namespace os::drivers::pci
{
struct TestFunction
{
    inline static u32 regs[512]{};
    inline static u32 bar0{0x1000};
    inline static bool owned{};
    inline static unsigned reads{};

    ok::Status find_class(u8, u8, u8, usize)
    {
        return {};
    }

    ok::Status configure_bars()
    {
        owned = false;
        regs[16] = 0;
        regs[17] = 1;
        regs[0] = 0x40;
        regs[1] = 8;
        regs[6] = 0x100;
        regs[5] = 0x200;
        return {};
    }

    uptr bar(u8) const
    {
        return reinterpret_cast<uptr>(regs);
    }

    void config16(u16 offset, u16 command)
    {
        assert(offset == 4 && (command & 4));
        owned = true;
    }

    void disable()
    {
        owned = false;
    }

    u32 config32(u16 offset) const
    {
        ++reads;
        if (offset == 0x10)
        {
            return bar0;
        }
        return offset == 4 ? (owned ? 0x406 : 0) : 0x0c033000;
    }
};
} // namespace os::drivers::pci

#define Function TestFunction
#include "drivers/usb/xhci.cpp"
#undef Function

namespace
{
using Pci = os::drivers::pci::TestFunction;
unsigned stuck, charges;
bool fail_run, refuse_publish, freeze;
Memory* model_memory;
constexpr u64 bus = 0x400000;

u64 ticks;
} // namespace

namespace ok::arch
{
Status initialize_clock()
{
    return {};
}

Result<u64> monotonic_nanoseconds()
{
    auto& command = Pci::regs[16];
    auto& status = Pci::regs[17];
    if ((command & 1) && fail_run)
    {
        fail_run = false;
        return Status::io_error("clock");
    }
    if (command & 2)
    {
        if (stuck != 2)
        {
            command = 0;
        }
        status = stuck == 3 ? 1u << 11 : 1;
    }
    else if (stuck != 1 && !(status & (1u << 11)))
    {
        status = command & 1 ? 0 : 1;
    }
    if (freeze)
    {
        return ticks;
    }
    return ticks += 2'000'000'000;
}
} // namespace ok::arch

ok::Result<ok::DmaCoherentBuffer> ok::native_module_dma_allocate_coherent(
    const NativeModuleContext&,
    usize bytes,
    u64 mask
)
{
    assert(!Pci::owned && bytes == sizeof(Memory) && mask == 0xffffffff);
    ++charges;
    model_memory = static_cast<Memory*>(std::aligned_alloc(4096, bytes));
    assert(model_memory);
    return DmaCoherentBuffer{model_memory, bus, {}, bytes};
}

ok::Status ok::native_module_dma_free_coherent(const DmaCoherentBuffer& buffer)
{
    assert(charges && Pci::regs[16] == 0 && Pci::regs[17] == 1);
    --charges;
    std::free(buffer.cpu);
    return {};
}

ok::Status ok::native_module_publish_device(
    const NativeModuleContext&,
    ModuleDeviceClass,
    std::string_view,
    std::string_view,
    void*
)
{
    return refuse_publish ? Status::busy("publication") : Status{};
}

int main()
{
    using enum ModuleShutdownPhase;
    NativeModuleContext context{};
    refuse_registration = true;
    assert(!init(context) && !ticks);
    refuse_registration = false;
    fail_run = true;
    assert(!init(context) && !charges && !Pci::regs[16] && !Pci::owned);
    registered_shutdown = nullptr;
    refuse_publish = true;
    assert(init(context).code() == StatusCode::busy && !charges && !Pci::regs[16]);
    registered_shutdown = nullptr;
    refuse_publish = false;
    assert(init(context) && registered_shutdown && charges == 1);
    assert(model_memory->segment.base == bus + offsetof(Memory, events));
    const auto reads = Pci::reads;
    assert(registered_shutdown(capability) && Pci::reads == reads);
    Pci::owned = false;
    assert(!registered_shutdown(preflight));
    Pci::owned = true;
    Pci::bar0 = 0x2000;
    assert(!registered_shutdown(preflight));
    Pci::bar0 = 0x1000;
    Pci::regs[17] = 4;
    assert(!registered_shutdown(capability));
    assert(!registered_shutdown(preflight));
    Pci::regs[17] = 0;
    const auto before = ticks;
    assert(registered_shutdown(capability) && registered_shutdown(preflight) && ticks == before);
    const auto ring = model_memory->segment.base;
    assert(registered_shutdown(stop) && Pci::regs[16] == 0 && Pci::regs[17] == 1);
    assert(model_memory->segment.base == ring && ring);
    assert(host.service().code() == StatusCode::no_device && !host.device_count() && !host.device(0));
    assert(host.control(0, {}, {}).code() == StatusCode::no_device);
    assert(host.start_interrupt(0).code() == StatusCode::no_device);
    assert(host.interrupt(0, {}).status().code() == StatusCode::no_device);
    for (unsigned fault = 1; fault <= 3; ++fault)
    {
        Xhci<Registers> controller;
        stuck = 0;
        assert(function.configure_bars() && controller.initialize(context, function));
        stuck = fault;
        freeze = true;
        assert(controller.shutdown(stop, function.bar(0)).code() == StatusCode::io_error);
        freeze = false;
        assert(controller.start_interrupt(0).code() == StatusCode::no_device);
    }
    Xhci<Registers> failed;
    stuck = 0;
    assert(function.configure_bars() && failed.initialize(context, function));
    const auto retained = charges;
    stuck = 2;
    assert(failed.unwind(Status::busy(), function).code() == StatusCode::busy && retained == charges && !Pci::owned);
    assert(!failed.initialize(context, function));
}
