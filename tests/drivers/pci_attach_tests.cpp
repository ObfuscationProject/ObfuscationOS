// Model the function's sizing masks and command register, with RAM for MMIO.
#include "drivers/pci/pci.hpp"
#if defined(TEST_NET)
#include "drivers/virtio/io.hpp"

namespace os::drivers::virtio
{
bool refuse_reset{};

template <>
inline void write<ok::u8>(uptr address, ok::u8 value)
{
    if (value || !refuse_reset)
    {
        *reinterpret_cast<volatile ok::u8*>(address) = value;
    }
}
} // namespace os::drivers::virtio

#include "drivers/virtio/net.cpp"
#elif defined(TEST_BLOCK)
#include "drivers/virtio/block.cpp"
#elif defined(TEST_RNG)
#include "drivers/virtio/rng.cpp"
#elif defined(TEST_DISPLAY)
#include "drivers/display/virtio_gpu.cpp"
#elif defined(TEST_INPUT)
#include "drivers/input/virtio_input.cpp"
#else
#include "drivers/usb/xhci.cpp"
#include "xhci_pin.hpp"
#endif

#include <cassert>
#include <cstdlib>

#include <sys/mman.h>

namespace ok::arch
{
Status initialize_clock()
{
    return {};
}

unsigned fail_tick{};

Result<u64> monotonic_nanoseconds()
{
    if (fail_tick && !--fail_tick)
    {
        return Status::fault();
    }
    static u64 now;
    return now += 2'000'000'000;
}
} // namespace ok::arch

namespace ok::interrupt
{
bool platform_irqs_started()
{
    return false;
}

Status bind_device_irq(DeviceBinding&, IrqLine, IrqTrigger)
{
    std::abort();
}

Status unbind_device_irq(DeviceBinding&)
{
    std::abort();
}

void count_device_wait(DeviceCompletion&)
{
    std::abort();
}

bool wait_for_event(EventSequence&, usize, u64, IrqLine)
{
    std::abort();
}

usize drain_platform_irqs()
{
    std::abort();
}

Result<PlatformLine> pci_intx_line(u8, u8, u8)
{
    std::abort();
}

void post_event(EventSource)
{
    std::abort();
}
#if defined(TEST_INPUT)
Status bind_input_irq(InputIrq&, IrqLine, IrqTrigger, InputArm)
{
    std::abort();
}

Status unbind_input_irq(InputIrq&)
{
    std::abort();
}
#endif
} // namespace ok::interrupt

#if !defined(TEST_NET) && !defined(TEST_BLOCK) && !defined(TEST_RNG)
namespace ok
{
#if defined(TEST_INPUT)
bool allow_dma{}, charged{};
alignas(4096) std::byte storage[sizeof(Queue)]{};
#endif
Result<DmaCoherentBuffer> native_module_dma_allocate_coherent(
    const NativeModuleContext&,
    [[maybe_unused]] usize bytes,
    u64
)
{
#if defined(TEST_INPUT)
    if (allow_dma)
    {
        assert(!charged && bytes == sizeof(storage));
        charged = true;
        return DmaCoherentBuffer{storage, 0x800000, {}, bytes};
    }
#endif
    return Status::busy("no queue memory");
}

Status native_module_dma_free_coherent([[maybe_unused]] const DmaCoherentBuffer& buffer)
{
#if defined(TEST_INPUT)
    assert(charged && buffer.cpu == storage);
    charged = false;
    return {};
#else
    std::abort();
#endif
}
} // namespace ok
#endif

namespace ok::arch
{
std::array<u32, 64> regs{};
std::array<u32, 6> masks{};
unsigned writes{};
bool reject_restore{};
u16 last{};

u32 pci_config_read(PciFunction f, u16 offset)
{
    if (f.slot != 2 || f.function)
    {
        return 0xffffffff;
    }
    const auto value = regs[offset / 4];
    if (offset >= 16 && offset < 40 && value == 0xffffffff)
    {
        return masks[offset / 4 - 4];
    }
    return value;
}

void pci_config_write(PciFunction f, u16 offset, u32 value)
{
    assert(f.slot == 2 && !f.function && offset >= 16 && offset < 40);
    assert(!(regs[1] & 7));
    ++writes;
    last = offset;
    if (reject_restore && offset == 20 && value == 3)
    {
        return;
    }
    regs[offset / 4] = value;
}

void pci_config_update(PciFunction f, u16 offset, u32 clear, u32 set)
{
    assert(f.slot == 2 && !f.function && offset == 4 && !((clear | set) >> 16));
    last = offset;
    regs[1] = (regs[1] & ~clear) | set;
}
} // namespace ok::arch

int main()
{
    using namespace ok;
    using namespace ok::arch;
#if defined(TEST_NET)
    constexpr u32 id = 0x1041;
#elif defined(TEST_BLOCK)
    constexpr u32 id = 0x1042;
#elif defined(TEST_RNG)
    constexpr u32 id = 0x1044;
#elif defined(TEST_DISPLAY)
    constexpr u32 id = 0x1050;
#elif defined(TEST_INPUT)
    constexpr u32 id = 0x1052;
#else
    constexpr u32 id = 0x000d;
#endif
    regs[0] = (id << 16) | 0x1af4;
    regs[1] = 0x80100147;
    regs[2] = 0x0c033000;
    regs[4] = 0x80000004;
    regs[5] = 3;
    regs[6] = 0x90000000;
    regs[7] = 0xc001;
    masks = {0xfffff004, 0xffffffff, 0xffe00000};
    regs[0x34 / 4] = 0x40;
    regs[0x40 / 4] = 0x01100009;
    regs[0x4c / 4] = 64;

#if defined(TEST_DISPLAY) || defined(TEST_INPUT)
    os::drivers::virtio::PciTransport device;
    auto attach = [&] { return device.discover(id, 0); };
#elif defined(TEST_NET) || defined(TEST_BLOCK) || defined(TEST_RNG)
    os::drivers::PciTransport device;
    auto attach = [&] { return device.discover(); };
#else
    os::drivers::pci::Function device;
    auto attach = [&]
    {
        assert(device.find_class(0x0c, 3, 0x30, 0));
        return device.configure_bars();
    };
#endif
    const auto original = regs;
    assert(!attach() && writes);
    assert(last == 4 && regs == original);
    masks[2] = 0xffffe000;
    auto* page = reinterpret_cast<void*>(pci_driver_slot(2) + pci_driver_slot_size - 4096);
    assert(mmap(page, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == page);
#if defined(TEST_NET) || defined(TEST_BLOCK) || defined(TEST_RNG) || defined(TEST_DISPLAY) || defined(TEST_INPUT)
    // Common config is valid, but notification and ISR capabilities are missing.
    writes = 0;
    assert(!attach() && writes && last == 4 && regs == original);
    assert(!device.common_ && !device.bars_[0] && !device.bar_sizes_[2]);
    regs[0x40 / 4] |= 0x5000;
    regs[0x50 / 4] = 0x02146409;
    regs[0x58 / 4] = 64;
    regs[0x5c / 4] = 4;
    regs[0x64 / 4] = 0x03107409;
    regs[0x6c / 4] = 68;
    regs[0x70 / 4] = 1;
    regs[0x74 / 4] = 0x04100009;
    regs[0x7c / 4] = 72;
    regs[0x80 / 4] = 8;
    // A real probe sees no features or fails to allocate its first queue.
    const auto before = regs;
#if defined(TEST_DISPLAY) || defined(TEST_INPUT)
    NativeModuleContext context{};
#if defined(TEST_DISPLAY)
    auto& driver = gpu;
    assert(driver.initialize(context).code() == StatusCode::busy);
#else
    auto& driver = devices[0];
    assert(driver.initialize(context, 0).code() == StatusCode::busy);
#endif
    assert(driver.reset());
#if defined(TEST_DISPLAY)
    assert(!memory_ && !driver.claimed_ && !driver.transport_.common_);
#else
    assert(!driver.queue_ && !driver.claimed_ && !driver.transport_.common_);
    allow_dma = true;
    assert(!driver.initialize(context, 0) && driver.claimed_ && charged);
    reject_restore = true;
    assert(!driver.reset() && !driver.claimed_ && charged && !driver.initialize(context, 0));
    reject_restore = false;
    assert(!mprotect(page, 4096, PROT_NONE));
    assert(driver.reset() && !charged && regs == before);
    assert(!mprotect(page, 4096, PROT_READ | PROT_WRITE));
#endif
#elif defined(TEST_NET)
    assert(os::drivers::virtio_net_device().start().code() == StatusCode::unsupported);
    assert(!os::drivers::owner && !os::drivers::transport.common_);
#elif defined(TEST_BLOCK)
    os::drivers::NativeDisk disk(os::drivers::native_queue);
    assert(!disk.initialize() && !disk.transport_.common_);
#else
    os::drivers::VirtioRng rng(os::drivers::native_queue);
    assert(!rng.initialize() && !rng.transport_.common_);
#endif
    assert(regs == before && last == 4 && !static_cast<u8*>(page)[20]);
#if defined(TEST_NET)
    // Lose the reset clock after negotiation fails. Only a later reset can release ownership.
    auto& nic = os::drivers::virtio_net_device();
    os::drivers::virtio::refuse_reset = true;
    fail_tick = 1;
    assert(!nic.start() && os::drivers::owner == &nic && !nic.start());
    assert((regs[1] & 0x407) == 0x406 && os::drivers::transport.common_);
    os::drivers::virtio::refuse_reset = false;
    reject_restore = true;
    assert(!nic.stop() && os::drivers::owner == &nic && !nic.start() && !nic.shutdown_owner());
    assert(!(regs[1] & 7));
    reject_restore = false;
    // A retry can use configuration space only.
    assert(!mprotect(page, 4096, PROT_NONE));
    assert(nic.stop() && regs == before && !os::drivers::transport.common_);
    assert(!mprotect(page, 4096, PROT_READ | PROT_WRITE));
    reject_restore = true;
    assert(!nic.start() && os::drivers::owner == &nic && !nic.start());
    reject_restore = false;
    assert(nic.stop() && regs == before && !os::drivers::owner);
    assert(nic.start().code() == StatusCode::unsupported && regs == before);
#endif
    assert(attach() && (regs[1] & 0x407) == 0x406);
    assert(device.common_ == (regs[4] & ~15u));
#else
    assert(!device.bar(0) && !device.bar_size(0));
    const auto refused = device.configure_bars(
        [&]
        {
            assert((regs[1] & 0x407) == 0x402 && device.bar(0));
            return Status::fault();
        }
    );
    assert(refused.code() == StatusCode::fault);
    assert(last == 4 && regs == original && !device.bar(0) && !device.bar_size(0));
    // Firmware left mastering enabled. This controller never reports HCHalted.
    NativeModuleContext context{};
    static_cast<u8*>(page)[0] = 0x40;
    assert(host.initialize(context).code() == StatusCode::io_error);
    auto safe = original;
    safe[1] &= ~4u;
    assert(regs == safe && last == 4);
    assert(attach() && (regs[1] & 0x407) == 0x402);
    assert(device.bar(0) == (regs[4] & ~15u));
#endif
    assert(!munmap(page, 4096));
    const auto end = pci_driver_slot(2) + pci_driver_slot_size;
    assert((regs[4] & ~15u) == end - 0x1000 && regs[6] == end - 0x4000);
    assert(!regs[5] && regs[7] == original[7] && last == 4);
    assert((regs[1] & ~0x407u) == (original[1] & ~0x407u));
}

#if defined(TEST_DISPLAY)
namespace ok
{
Status native_module_copy_to_user(const ModuleCall&, uptr, const void*, usize)
{
    std::abort();
}

void native_module_log(const NativeModuleContext&, std::string_view)
{
    std::abort();
}

Result<void*> native_module_allocate(const NativeModuleContext&, usize, AllocationContext)
{
    std::abort();
}

Status native_module_free(const NativeModuleContext&, void*, usize)
{
    std::abort();
}

Result<u64> native_module_dma_map(uptr, usize, DmaDirection, u64)
{
    std::abort();
}

Status native_module_dma_unmap(u64, usize, DmaDirection)
{
    std::abort();
}

Status native_module_dma_sync_for_device(u64, usize, DmaDirection)
{
    std::abort();
}
} // namespace ok
#endif
