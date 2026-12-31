// Native module "ramfb": QEMU's firmware-configured framebuffer (fw_cfg file
// "etc/ramfb") as a seat0 scanout, published as "ramfb0".
//
// The kernel rescue console also scans out through ramfb: at boot it points
// the firmware at its own memory. While a seat lease holder presents here,
// activate() points the firmware at this module's framebuffer instead; when
// the lease ends the kernel points it back (ok_platform_display_reclaim), so
// stop settles both firmware descriptors before retirement.
//
// fw_cfg exists on the PC (I/O ports 0x510) and on the Arm, RISC-V and
// LoongArch virt boards (MMIO); Malta and ppce500 have none, and the module
// reports its device absent there.

#include <ok/core/module_services.hpp>
#include <ok/display/device.hpp>
#include "../virtio/transport.hpp"

#include <atomic>

namespace
{
using namespace ok;
using os::drivers::virtio::barrier;

constexpr u32 width = 640, height = 480, pitch = width * 4;

#if defined(__x86_64__) || defined(__i386__)
constexpr bool io_port = true;
constexpr uptr fw_cfg_base = 0x510;
#elif defined(__aarch64__) || defined(__arm__)
constexpr bool io_port = false;
constexpr uptr fw_cfg_base = 0x09020000;
#elif defined(__riscv)
constexpr bool io_port = false;
constexpr uptr fw_cfg_base = 0x10100000;
#elif defined(__loongarch__)
constexpr bool io_port = false;
constexpr uptr fw_cfg_base = 0x1e020000;
#else
#define OS_RAMFB_ABSENT 1
#endif

constexpr u16 bswap16(u16 value)
{
    return static_cast<u16>((value << 8) | (value >> 8));
}

// Open-coded: without Zbb, RISC-V GCC calls libgcc's __bswapsi2/__bswapdi2,
// which the kernel does not export to modules.
constexpr u32 bswap32(u32 value)
{
    return (value >> 24) | ((value >> 8) & 0xff00u) | ((value << 8) & 0xff0000u) | (value << 24);
}

constexpr u64 bswap64(u64 value)
{
    return (u64{bswap32(static_cast<u32>(value))} << 32) | bswap32(static_cast<u32>(value >> 32));
}

#if !defined(OS_RAMFB_ABSENT)
// fw_cfg is big-endian on the wire; every profile with fw_cfg here is little-endian.
static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__);

struct DmaAccess
{
    volatile u32 control;
    volatile u32 length;
    volatile u64 address;
};

struct Config
{
    u64 address;
    u32 fourcc, flags, width, height, stride;
};

constexpr u32 config_bytes = 28;
constexpr u32 dma_error = 1, dma_select = 8, dma_write = 16;

#ifdef OS_RAMFB_HOSTED_PORTS
void select(u16);
u8 read8();
#else
void select(u16 selector)
{
    if constexpr (io_port)
    {
        asm volatile("outw %0, %1" : : "a"(selector), "Nd"(static_cast<u16>(fw_cfg_base)) : "memory");
    }
    else
    {
        barrier();
        *reinterpret_cast<volatile u16*>(fw_cfg_base + 8) = bswap16(selector);
        barrier();
    }
}

u8 read8()
{
    if constexpr (io_port)
    {
        u8 value = 0;
        asm volatile("inb %1, %0" : "=a"(value) : "Nd"(static_cast<u16>(fw_cfg_base + 1)) : "memory");
        return value;
    }
    else
    {
        auto value = *reinterpret_cast<volatile u8*>(fw_cfg_base);
        barrier();
        return value;
    }
}

#endif

u32 read_be(usize bytes)
{
    u32 value = 0;
    for (usize index = 0; index < bytes; ++index)
    {
        value = (value << 8) | read8();
    }
    return value;
}

#ifdef OS_RAMFB_HOSTED_PORTS
void write_dma_address(uptr address);
#else
void write_dma_address(uptr address)
{
    if constexpr (io_port)
    {
        const auto wide = static_cast<u64>(address);
        asm volatile("outl %0, %1"
                     :
                     : "a"(bswap32(static_cast<u32>(wide >> 32))), "Nd"(static_cast<u16>(fw_cfg_base + 4))
                     : "memory");
        asm volatile("outl %0, %1"
                     :
                     : "a"(bswap32(static_cast<u32>(wide))), "Nd"(static_cast<u16>(fw_cfg_base + 8))
                     : "memory");
    }
    else
    {
        *reinterpret_cast<volatile u64*>(fw_cfg_base + 16) = bswap64(address);
    }
}

#endif

// Firmware has no cancel command. A late successful write needs a second
// write, even if no lease holder ever calls activate again.
struct Activation
{
    alignas(16) DmaAccess dma{};
    Config rescue{};
    u16 selector{};
    std::atomic<u32> pending{};
    bool restoring{};
    NativeModuleContext context{};
    KernelTimer timer{retry, this};

    template <class Notify>
    void submit(const Config& config, Notify notify)
    {
        barrier();
        dma.control = bswap32((u32{selector} << 16) | dma_select | dma_write);
        dma.length = bswap32(config_bytes);
        dma.address = bswap64(ok::arch::physical_address(&config));
        barrier();
        notify(ok::arch::physical_address(&dma));
        barrier();
    }

    void schedule()
    {
        auto now = arch::monotonic_nanoseconds();
        native_module_timer_arm(context, timer, (now ? now.value() : timer.deadline) + 10'000'000);
    }

    static void retry(KernelTimer* timer)
    {
        auto& self = *static_cast<Activation*>(timer->data);
        if (!self.recover(write_dma_address))
        {
            self.schedule();
        }
    }

    template <class Notify>
    bool recover(Notify notify)
    {
        const u32 control = bswap32(dma.control);
        if (control & ~dma_error)
        {
            return false;
        }
        barrier();
        if (restoring ? control == 0 : control == dma_error)
        {
            restoring = false;
            pending.store(0, std::memory_order_release);
            return true;
        }
        restoring = true;
        submit(rescue, notify);
        return false;
    }

    template <class Notify>
    Status activate(const Config& config, Notify notify, bool retry_rescue = true)
    {
        if (pending.load(std::memory_order_acquire))
        {
            return Status::busy("ramfb rescue pending");
        }
        auto started = arch::monotonic_nanoseconds();
        if (!started)
        {
            return started.status();
        }
        submit(config, notify);
        os::drivers::detail::PollLimit limit{started.value()};
        for (;;)
        {
            const u32 control = bswap32(dma.control);
            if (!(control & ~dma_error))
            {
                barrier();
                return control ? Status::io_error("fw_cfg refused the ramfb configuration") : Status::success();
            }
            auto now = arch::monotonic_nanoseconds();
            if (!now || limit.expired(now.value()) || now.value() - started.value() >= 1'000'000'000)
            {
                pending.store(1, std::memory_order_release);
                if (retry_rescue)
                {
                    schedule();
                }
                return now ? Status::io_error("fw_cfg DMA did not complete") : now.status();
            }
        }
    }
};
#endif

// At namespace scope so it stays in .bss, not in the module file.
alignas(4096) u32 framebuffer_[width * height]{};

class RamFb final : public display::ScanoutDevice
{
public:
    Status initialize([[maybe_unused]] const NativeModuleContext& context)
    {
#if defined(OS_RAMFB_ABSENT)
        return Status::not_found("this board has no fw_cfg");
#else
        select(0);
        if (read8() != 'Q' || read8() != 'E' || read8() != 'M' || read8() != 'U')
        {
            return Status::not_found("no fw_cfg interface");
        }
        select(0x19); // The file directory.
        const u32 count = read_be(4);
        for (u32 entry = 0; entry < count && entry < 256; ++entry)
        {
            static_cast<void>(read_be(4));
            const auto file = static_cast<u16>(read_be(2));
            static_cast<void>(read_be(2));
            constexpr char wanted[] = "etc/ramfb";
            bool match = true;
            for (usize index = 0; index < 56; ++index)
            {
                const char actual = static_cast<char>(read8());
                if (index < sizeof(wanted) && actual != wanted[index])
                {
                    match = false;
                }
            }
            if (match)
            {
                activation_.context = context;
                activation_.selector = file;
                select(file);
                auto* bytes = reinterpret_cast<u8*>(&activation_.rescue);
                for (usize i = 0; i < config_bytes; ++i)
                {
                    bytes[i] = read8();
                }
                if (!activation_.rescue.address)
                {
                    return Status::no_device("ramfb has no rescue mapping");
                }
                config_ = {
                    bswap64(ok::arch::physical_address(framebuffer_)),
                    bswap32(u32{'X'} | u32{'R'} << 8 | u32{'2'} << 16 | u32{'4'} << 24),
                    0,
                    bswap32(width),
                    bswap32(height),
                    bswap32(pitch)
                };
                return Status::success();
            }
        }
        return Status::not_found("fw_cfg has no etc/ramfb (no ramfb device)");
#endif
    }

    display::ScanoutMode mode() const override
    {
        return {width, height, pitch, 60000, false};
    }

    u32* framebuffer() override
    {
        return framebuffer_;
    }

    Status activate() override
    {
#if defined(OS_RAMFB_ABSENT)
        return Status::no_device("no ramfb");
#else
        if (stopped_)
        {
            return Status::no_device("ramfb shut down");
        }
        // A late platform reclaim would overwrite the new scanout.
        if (auto status = display::settle_rescue_console(false); !status)
        {
            return status;
        }
        auto status = activation_.activate(config_, write_dma_address);
        if (status)
        {
            restore_required_ = true;
        }
        return status;
#endif
    }

    Status flush(u32, u32, u32, u32) override
    {
        return Status::success();
    }

    Status deactivate() override
    {
        // Lease release leaves both rescue obligations for retirement.
        return Status::success();
    }

    Status shutdown(ModuleShutdownPhase phase)
    {
#if defined(OS_RAMFB_ABSENT)
        static_cast<void>(phase);
        return Status::no_device("no ramfb");
#else
        if (stopped_ || !activation_.selector || config_.address != bswap64(ok::arch::physical_address(framebuffer_))
            || !activation_.rescue.address)
        {
            return Status::unsupported("ramfb has no original rescue scanout");
        }
        switch (phase)
        {
            case ModuleShutdownPhase::capability:
            case ModuleShutdownPhase::preflight:
                return settle(phase);
            case ModuleShutdownPhase::stop:
            {
                auto status = settle(phase);
                stopped_ = status.code() != StatusCode::busy;
                return status;
            }
        }
        return Status::unsupported();
#endif
    }

    Status settle(ModuleShutdownPhase phase)
    {
#if !defined(OS_RAMFB_ABSENT)
        if (pending() || (bswap32(activation_.dma.control) & ~dma_error))
        {
            return Status::busy("ramfb firmware transfer pending");
        }
        const bool finish = phase == ModuleShutdownPhase::stop;
        auto status = display::settle_rescue_console(finish);
        // The last lease is gone. Stop can wait for its platform reclaim.
        if (phase == ModuleShutdownPhase::preflight && status.code() == StatusCode::busy)
        {
            return {};
        }
        // A refused platform write has already returned its descriptor.
        if (!finish || (!status && status.code() != StatusCode::io_error))
        {
            return status;
        }
        if (restore_required_)
        {
            // Retirement cannot queue timer work.
            if (auto restored = activation_.activate(activation_.rescue, write_dma_address, false); !restored)
            {
                return restored;
            }
            restore_required_ = false;
        }
#else
        static_cast<void>(phase);
#endif
        return {};
    }

    bool pending() const
    {
#if defined(OS_RAMFB_ABSENT)
        return false;
#else
        return activation_.pending.load(std::memory_order_acquire);
#endif
    }

private:
#if !defined(OS_RAMFB_ABSENT)
    bool restore_required_{};
    bool stopped_{};
    Activation activation_{};
    alignas(16) Config config_{};
#endif
};

RamFb ramfb;
constexpr std::string_view device_name{"ramfb0"};

Status shutdown(ModuleShutdownPhase phase)
{
    return ramfb.shutdown(phase);
}

Status init(NativeModuleContext& context)
{
    if (auto status = native_module_register_shutdown(context, shutdown); !status)
    {
        return status;
    }
    if (auto status = ramfb.initialize(context); !status)
    {
        return status;
    }
    return native_module_publish_device(
        context,
        ModuleDeviceClass::display,
        device_name,
        display::scanout_interface,
        static_cast<display::ScanoutDevice*>(&ramfb)
    );
}

Status exit(NativeModuleContext& context)
{
    if (auto status = ramfb.settle(ModuleShutdownPhase::stop); !status)
    {
        return status;
    }
    return native_module_withdraw_device(context, device_name);
}
} // namespace

OK_NATIVE_MODULE("ramfb", "1", init, exit);
