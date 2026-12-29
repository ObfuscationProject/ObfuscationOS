#include <ok/core/module_services.hpp>
#include "drivers/pci/pci.hpp"
#include "module_shutdown_model.hpp"
#include "xhci_pin.hpp"

#include <cstdlib>

namespace os::drivers::pci
{
struct TestFunction
{
    inline static u32 regs[512]{};
    inline static u32 bar0{0x1000};
    inline static bool owned{}, refuse_master{}, refuse_disable{}, refuse_restore{};
    inline static unsigned reads{};

    ok::Status find_class(u8, u8, u8, usize)
    {
        return {};
    }

    template <class Probe>
    ok::Status configure_bars(Probe probe)
    {
        owned = false;
        regs[16] = 0;
        regs[17] = 1;
        regs[0] = 0x40;
        regs[1] = 8;
        regs[6] = 0x100;
        regs[5] = 0x200;
        return probe();
    }

    uptr bar(u8) const
    {
        return reinterpret_cast<uptr>(regs);
    }

    void update_command(u16 clear, u16 set)
    {
        assert(!clear && set == 4);
        owned = true;
    }

    ok::Status command(u16 value)
    {
        assert(value == 0x406);
        if (refuse_master)
        {
            return ok::Status::fault();
        }
        owned = true;
        return {};
    }

    bool pending_window() const
    {
        return refuse_restore;
    }

    ok::Status restore_window()
    {
        assert(!owned);
        return refuse_restore ? ok::Status::fault() : ok::Status{};
    }

    ok::Status disable()
    {
        if (refuse_disable)
        {
            return ok::Status::fault();
        }
        owned = false;
        return {};
    }

    ok::Status disable_bus_master()
    {
        return disable();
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

void ok::native_module_log(const NativeModuleContext&, std::string_view)
{
}

ok::Status ok::native_module_withdraw_device(const NativeModuleContext&, std::string_view)
{
    return {};
}

int main()
{
    using enum ModuleShutdownPhase;
    NativeModuleContext context{};
    refuse_registration = true;
    assert(!init(context) && !ticks);
    refuse_registration = false;
    Xhci rejected;
    Pci::refuse_master = true;
    assert(!rejected.initialize(context) && !Pci::owned && !charges && !pins);
    Pci::refuse_master = false;
    fail_run = true;
    assert(!init(context) && !charges && !Pci::regs[16]);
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
    assert(registered_shutdown(stop) && !Pci::owned && !pins);
    for (int i = 0; i < 2; ++i)
    {
        Xhci quarantined;
        assert(quarantined.initialize(context));
        const auto before = charges;
        Pci::refuse_disable = i == 0;
        Pci::refuse_restore = i == 1;
        assert(!quarantined.unwind(Status::busy()) && charges == before && !quarantined.initialize(context));
        Pci::refuse_disable = Pci::refuse_restore = false;
        const auto halted_at = ticks;
        assert(quarantined.unwind(Status::busy()).code() == StatusCode::busy);
        assert(charges + 1 == before && ticks == halted_at);
        assert(quarantined.initialize(context));
        assert(!quarantined.unwind(Status::busy()) && charges + 1 == before);
    }
    assert(host.service().code() == StatusCode::no_device);
    assert(host.control(0, {}, {}).code() == StatusCode::no_device);
    assert(host.start_interrupt(0).code() == StatusCode::no_device);
    assert(host.interrupt(0, {}).status().code() == StatusCode::no_device);
    for (unsigned fault = 1; fault <= 3; ++fault)
    {
        Xhci controller;
        stuck = 0;
        assert(controller.initialize(context));
        stuck = fault;
        freeze = true;
        assert(controller.shutdown(stop).code() == StatusCode::io_error);
        assert(!Pci::owned);
        freeze = false;
        assert(controller.start_interrupt(0).code() == StatusCode::no_device);
    }
    Xhci failed;
    stuck = 0;
    assert(failed.initialize(context));
    const auto retained = charges;
    stuck = 2;
    assert(!failed.unwind(Status::busy()) && retained == charges);
    assert(!Pci::owned && !failed.initialize(context));
}
