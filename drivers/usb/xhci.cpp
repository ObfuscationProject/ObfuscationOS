// Native module "xhci": a polled xHCI host controller driver (xHCI 1.2) for
// QEMU's qemu-xhci on the PCI profiles. At init it resets the controller,
// sets up the command ring and one event ring, resets every connected root
// port, enables a slot for each device, addresses it, reads its device and
// configuration descriptors, selects the first interface with an interrupt IN
// endpoint and sets the configuration. It publishes the result as "xhci0"
// (os.usb.host.v2, drivers/usb/usb.hpp); class drivers issue their own class
// requests and start interrupt transfers through it.
//
// Limits: root-hub devices only (no hubs), one interrupt IN endpoint per
// device, no isochronous or bulk
// endpoints. Completions are polled from the event ring.

#include <ok/arch/clock.hpp>
#include <ok/core/module_services.hpp>
#include "../pci/pci.hpp"
#include "../virtio/io.hpp"
#include "../virtio/poll.hpp"
#include "usb.hpp"

#include <new>

namespace
{
using namespace ok;
namespace vio = os::drivers::virtio;
namespace usb = os::drivers::usb;
using vio::little;

constexpr u64 timeout_ns = 1'000'000'000;
constexpr usize ring_size = 32; // TRBs per transfer/command ring, the last is the link.
constexpr usize event_ring_size = 64;
constexpr usize max_slots = 8;
constexpr usize report_bytes = 64;

enum : u32
{
    trb_normal = 1,
    trb_setup = 2,
    trb_data = 3,
    trb_status = 4,
    trb_link = 6,
    trb_enable_slot = 9,
    trb_address_device = 11,
    trb_configure_endpoint = 12,
    trb_transfer_event = 32,
    trb_command_completion = 33,
};

constexpr u32 code_success = 1, code_short_packet = 13;

struct Trb
{
    u64 parameter;
    u32 status;
    u32 control;
};

static_assert(sizeof(Trb) == 16);

struct alignas(64) Ring
{
    Trb trbs[ring_size]{};
    usize index{0};
    u32 cycle{0}; // init_ring sets the producer cycle.
};

struct alignas(64) EventSegment
{
    u64 base;
    u32 size, reserved;
};

void wmb()
{
    vio::barrier();
}

// A context is 32 or 64 bytes (HCCPARAMS1.CSZ); these are 64-byte slots and
// only their first 32 bytes are used when CSZ is 0, at the matching stride.
struct alignas(64) ContextBlock
{
    u32 words[33 * 16]{}; // Input control + slot + 31 endpoints, 64 bytes each.
};

struct Device
{
    usb::DeviceInfo info{};
    u8 slot{0};
    u8 dci{0};
    bool interrupt_running{false};
    alignas(64) ContextBlock output{};
    alignas(64) ContextBlock input{};
    alignas(64) Ring control{};
    alignas(64) Ring interrupt{};
    alignas(64) u8 buffers[4][report_bytes]{};
    usize ready_head{0}, ready_count{0};
    u8 ready[8][report_bytes]{};
    u16 ready_length[8]{};
    alignas(64) u8 descriptor[256]{};
};

struct alignas(4096) Memory
{
    u64 dcbaa[max_slots + 1]{};
    alignas(64) Ring command{};
    alignas(64) Trb events[event_ring_size]{};
    alignas(64) EventSegment segment{};
    Device devices[usb::max_devices]{};
};

class Xhci final : public usb::Host
{
public:
    Status initialize(const NativeModuleContext& context)
    {
        if (memory_)
        {
            return Status::busy("xHCI rings still charged");
        }
        if (auto status = pci_.find_class(0x0c, 0x03, 0x30, 0); !status)
        {
            return status;
        }
        if (auto status = arch::initialize_clock(); !status)
        {
            return status;
        }
        if (auto status = pci_.configure_bars([&] { return prepare(context); }); !status)
        {
            base_ = operational_ = runtime_ = doorbells_ = 0;
            bar0_ = 0;
            return status;
        }
        pci_.update_command(0, 4);
        write32(operational_ + 0x38, slots_);
        write64(operational_ + 0x30, dma(memory_->dcbaa));
        init_ring(memory_->command);
        write64(operational_ + 0x18, dma(memory_->command.trbs) | 1);
        memory_->segment = {little(dma(memory_->events)), little(static_cast<u32>(event_ring_size)), 0};
        event_index_ = 0;
        event_cycle_ = 1;
        const auto interrupter = runtime_ + 0x20;
        write32(interrupter + 8, 1);
        write64(interrupter + 0x18, dma(memory_->events));
        write64(interrupter + 0x10, dma(&memory_->segment));
        write32(operational_, read32(operational_) | 1); // Run.
        if (!wait([&] { return (read32(operational_ + 4) & 1) == 0; }))
        {
            return unwind(Status::io_error("xHCI did not run"));
        }

        running_ = true;
        for (unsigned port = 1; port <= ports_ && count_ < usb::max_devices; ++port)
        {
            if (auto status = enumerate(static_cast<u8>(port)); !status && status.code() != StatusCode::not_found)
            {
                report_failure_ = status;
            }
        }
        return Status::success();
    }

    Status unwind(Status failure)
    {
        running_ = false;
        // A failed reset keeps both the charge and the module image alive.
        if (halt_reset() && native_module_dma_free_coherent(buffer_))
        {
            memory_ = nullptr;
            buffer_ = {};
            count_ = 0;
        }
        return failure.code() == StatusCode::not_found ? Status::io_error("xHCI publication failed") : failure;
    }

    Status shutdown(ModuleShutdownPhase phase)
    {
        // Live requests may still select another function on the shared PCI ports.
        if (phase != ModuleShutdownPhase::capability
            && (pci_.config32(0x10) != bar0_ || ((bar0_ & 4) && pci_.config32(0x14))
                || (pci_.config32(4) & 0x406) != 0x406 || (pci_.config32(8) >> 8) != 0x0c0330))
        {
            return Status::unsupported("xHCI PCI ownership changed");
        }
        if (!running_ || !base_ || pci_.bar(0) != base_ || operational_ != base_ + read8(base_)
            || (read32(operational_) & 3) != 1 || (read32(operational_ + 4) & (1 | 4 | (1u << 11) | (1u << 12))))
        {
            return Status::unsupported("xHCI controller is no longer running");
        }
        switch (phase)
        {
            case ModuleShutdownPhase::capability:
            case ModuleShutdownPhase::preflight:
                return {};
            case ModuleShutdownPhase::stop:
                running_ = false;
                return halt_reset();
        }
        return Status::unsupported();
    }

    usize device_count() const override
    {
        return count_;
    }

    const usb::DeviceInfo* device(usize index) const override
    {
        return index < count_ ? &memory_->devices[index].info : nullptr;
    }

    Status control(usize index, const usb::Setup& setup, std::span<u8> data) override
    {
        if (!running_)
        {
            return Status::no_device("xHCI submissions closed");
        }
        if (index >= count_)
        {
            return Status::invalid_argument("no such USB device");
        }
        return control_transfer(memory_->devices[index], setup, data);
    }

    Status start_interrupt(usize index) override
    {
        if (!running_)
        {
            return Status::no_device("xHCI submissions closed");
        }
        if (index >= count_)
        {
            return Status::invalid_argument("no such USB device");
        }
        auto& device = memory_->devices[index];
        if (device.interrupt_running)
        {
            return Status::success();
        }
        if (!device.info.endpoint)
        {
            return Status::unsupported("USB device has no interrupt IN endpoint");
        }
        const u8 number = device.info.endpoint & 0x0f;
        device.dci = static_cast<u8>(number * 2 + 1);
        init_ring(device.interrupt);
        clear(device.input);
        word(device.input, 0, 1) = little(u32{1} | (u32{1} << device.dci)); // Add slot and endpoint.
        copy_slot(device);
        auto& slot0 = word(device.input, 1, 0);
        slot0 = little((little(slot0) & ~(0x1fu << 27)) | (u32{device.dci} << 27));
        const auto interval = endpoint_interval(device.info.speed, device.info.interval);
        auto* endpoint = &word(device.input, 1 + device.dci, 0);
        endpoint[0] = little(u32{interval} << 16);
        endpoint[1] = little((3u << 1) | (7u << 3) | (u32{device.info.max_packet} << 16)); // CErr 3, interrupt IN.
        const auto ring = dma(device.interrupt.trbs) | 1;
        endpoint[2] = little(static_cast<u32>(ring));
        endpoint[3] = little(static_cast<u32>(ring >> 32));
        endpoint[4] = little(u32{device.info.max_packet} | (u32{device.info.max_packet} << 16));
        if (auto status = command(dma(&device.input), 0, (trb_configure_endpoint << 10) | (u32{device.slot} << 24));
            !status)
        {
            return status;
        }
        const usize length = device.info.max_packet < report_bytes ? device.info.max_packet : report_bytes;
        for (auto& buffer : device.buffers)
        {
            enqueue(
                device.interrupt,
                dma(buffer),
                static_cast<u32>(length),
                (trb_normal << 10) | (1u << 5) | (1u << 2)
            );
        }
        device.interrupt_running = true;
        ring_doorbell(device.slot, device.dci);
        return Status::success();
    }

    Result<usize> interrupt(usize index, std::span<u8> report) override
    {
        if (!running_)
        {
            return Status::no_device("xHCI submissions closed");
        }
        if (index >= count_)
        {
            return Status::invalid_argument("no such USB device");
        }
        process_events();
        auto& device = memory_->devices[index];
        if (!device.ready_count)
        {
            return usize{0};
        }
        const usize length = device.ready_length[device.ready_head] < report.size()
                                 ? device.ready_length[device.ready_head]
                                 : report.size();
        for (usize i = 0; i < length; ++i)
        {
            report[i] = device.ready[device.ready_head][i];
        }
        device.ready_head = (device.ready_head + 1) % 8;
        --device.ready_count;
        return length;
    }

    [[nodiscard]] Status failure() const
    {
        return report_failure_;
    }

private:
    u64 dma(const void* pointer) const
    {
        return buffer_.bus + (reinterpret_cast<uptr>(pointer) - reinterpret_cast<uptr>(buffer_.cpu));
    }

    Status halt_reset()
    {
        write32(operational_, read32(operational_) & ~u32{1});
        if (!wait(
                [&]
                {
                    const auto state = read32(operational_ + 4);
                    return state != ~u32{0} && (state & 1);
                }
            ))
        {
            pci_.disable_bus_master();
            return Status::io_error("xHCI did not halt");
        }
        write32(operational_, 2);
        if (!wait([&] { return (read32(operational_) & 2) == 0 && (read32(operational_ + 4) & (1u << 11)) == 0; }))
        {
            pci_.disable_bus_master();
            return Status::io_error("xHCI did not reset");
        }

        return {};
    }

    // --- Registers (little-endian MMIO) ---
    static u8 read8(uptr address)
    {
        return *reinterpret_cast<volatile u8*>(address);
    }

    static u32 read32(uptr address)
    {
        return vio::read<u32>(address);
    }

    static void write32(uptr address, u32 value)
    {
        vio::write<u32>(address, value);
    }

    static void write64(uptr address, u64 value)
    {
        write32(address, static_cast<u32>(value));
        write32(address + 4, static_cast<u32>(value >> 32));
    }

    template <typename Predicate>
    static bool wait(Predicate&& predicate)
    {
        auto start = arch::monotonic_nanoseconds();
        if (!start)
        {
            return false;
        }
        os::drivers::detail::PollLimit limit{start.value()};
        for (;;)
        {
            if (predicate())
            {
                return true;
            }
            auto now = arch::monotonic_nanoseconds();
            if (!now || limit.expired(now.value()) || now.value() - start.value() > timeout_ns)
            {
                return predicate();
            }
        }
    }

    // --- Rings ---
    static void init_ring(Ring& ring)
    {
        for (auto& trb : ring.trbs)
        {
            trb = {};
        }
        ring.index = 0;
        ring.cycle = 1;
    }

    // Writes one TRB with the producer cycle bit and returns its address.
    u64 enqueue(Ring& ring, u64 parameter, u32 status, u32 control)
    {
        auto& trb = ring.trbs[ring.index];
        trb.parameter = little(parameter);
        trb.status = little(status);
        wmb();
        trb.control = little(control | ring.cycle);
        wmb();
        const auto address = dma(&trb);
        if (++ring.index == ring_size - 1)
        {
            auto& link = ring.trbs[ring_size - 1];
            link.parameter = little(dma(ring.trbs));
            link.status = 0;
            wmb();
            link.control = little((trb_link << 10) | 2u | ring.cycle); // Toggle cycle.
            ring.index = 0;
            ring.cycle ^= 1;
        }
        return address;
    }

    void ring_doorbell(u8 slot, u8 target)
    {
        write32(doorbells_ + 4u * slot, target);
    }

    // --- Events ---
    struct Completion
    {
        bool done{false};
        u32 code{0};
        u32 control{0};
        u32 remaining{0};
    };

    // Consumes the event ring. A command completion for `wanted` or a
    // transfer event for (`slot`, `dci`, `transfer`) is returned through
    // `completion`; interrupt transfers are queued on their device.
    void process_events(u64 wanted = 0, Completion* completion = nullptr)
    {
        bool consumed = false;
        for (;;)
        {
            auto& event = memory_->events[event_index_];
            wmb();
            const auto control = little(*reinterpret_cast<volatile u32*>(&event.control));
            if ((control & 1) != event_cycle_)
            {
                break;
            }
            vio::barrier(); // The cycle bit publishes the rest of the TRB.
            const auto parameter = little(event.parameter);
            const auto status = little(event.status);
            const auto type = (control >> 10) & 0x3f;
            if (completion && parameter == wanted && (type == trb_command_completion || type == trb_transfer_event))
            {
                *completion = {true, status >> 24, control, status & 0xffffff};
            }
            else if (type == trb_transfer_event)
            {
                interrupt_complete(
                    static_cast<u8>(control >> 24),
                    static_cast<u8>((control >> 16) & 0x1f),
                    parameter,
                    status
                );
            }
            if (++event_index_ == event_ring_size)
            {
                event_index_ = 0;
                event_cycle_ ^= 1;
            }
            consumed = true;
        }
        if (consumed)
        {
            write64(runtime_ + 0x20 + 0x18, dma(&memory_->events[event_index_]) | 8); // EHB clears.
        }
    }

    void interrupt_complete(u8 slot, u8 dci, u64 trb, u32 status)
    {
        for (usize index = 0; index < count_; ++index)
        {
            auto& device = memory_->devices[index];
            if (device.slot != slot || device.dci != dci || !device.interrupt_running)
            {
                continue;
            }
            const auto code = status >> 24;
            // Which buffer: the completed TRB's parameter names it.
            u64 buffer = 0;
            const u8* source = nullptr;
            for (const auto& entry : device.interrupt.trbs)
            {
                if (dma(&entry) == trb)
                {
                    buffer = little(entry.parameter);
                }
            }
            for (auto& candidate : device.buffers)
            {
                if (buffer && dma(candidate) == buffer)
                {
                    source = candidate;
                }
            }
            const usize length = device.info.max_packet < report_bytes ? device.info.max_packet : report_bytes;
            const auto remaining = status & 0xffffff;
            if (source && (code == code_success || code == code_short_packet) && remaining <= length
                && device.ready_count < 8)
            {
                const auto slot_index = (device.ready_head + device.ready_count) % 8;
                for (usize i = 0; i < length - remaining; ++i)
                {
                    device.ready[slot_index][i] = source[i];
                }
                device.ready_length[slot_index] = static_cast<u16>(length - remaining);
                ++device.ready_count;
            }
            if (source)
            {
                enqueue(device.interrupt, buffer, static_cast<u32>(length), (trb_normal << 10) | (1u << 5) | (1u << 2));
                ring_doorbell(device.slot, device.dci);
            }
            return;
        }
    }

    Status command(u64 parameter, u32 status, u32 control, u32* slot = nullptr)
    {
        const auto address = enqueue(memory_->command, parameter, status, control);
        ring_doorbell(0, 0);
        Completion completion{};
        if (!wait(
                [&]
                {
                    process_events(address, &completion);
                    return completion.done;
                }
            ))
        {
            return Status::io_error("xHCI command timed out");
        }
        if (completion.code != code_success)
        {
            return Status::io_error("xHCI command failed");
        }
        if (slot)
        {
            *slot = completion.control >> 24;
        }
        return Status::success();
    }

    // --- Contexts ---
    u32& word(ContextBlock& block, usize context, usize index)
    {
        return block.words[context * context_words_ + index];
    }

    static void clear(ContextBlock& block)
    {
        for (auto& value : block.words)
        {
            value = 0;
        }
    }

    void copy_slot(Device& device)
    {
        for (usize i = 0; i < 8; ++i)
        {
            word(device.input, 1, i) = word(device.output, 0, i);
        }
    }

    static u8 endpoint_interval(usb::Speed speed, u8 interval)
    {
        if (speed == usb::Speed::full || speed == usb::Speed::low)
        {
            // bInterval frames of 1 ms, as a power of two of 125 us units.
            u8 exponent = 3;
            while (exponent < 10 && (1u << (exponent - 3)) < interval)
            {
                ++exponent;
            }
            return exponent;
        }
        return interval ? static_cast<u8>(interval - 1) : 0;
    }

    // --- Control transfers ---
    Status control_transfer(Device& device, const usb::Setup& setup, std::span<u8> data)
    {
        const bool in = setup.request_type & 0x80;
        if (data.size() > sizeof(device.descriptor))
        {
            return Status::invalid_argument("control transfer too long");
        }
        if (!in)
        {
            for (usize i = 0; i < data.size(); ++i)
            {
                device.descriptor[i] = data[i];
            }
        }
        const u64 packet = u64{setup.request_type} | (u64{setup.request} << 8) | (u64{setup.value} << 16)
                           | (u64{setup.index} << 32) | (u64{data.size()} << 48);
        const u32 transfer_type = data.empty() ? 0 : in ? 3 : 2;
        enqueue(device.control, packet, 8, (trb_setup << 10) | (1u << 6) | (transfer_type << 16));
        if (!data.empty())
        {
            enqueue(
                device.control,
                dma(device.descriptor),
                static_cast<u32>(data.size()),
                (trb_data << 10) | (in ? 1u << 16 : 0)
            );
        }
        const auto status_trb =
            enqueue(device.control, 0, 0, (trb_status << 10) | (1u << 5) | ((data.empty() || !in) ? 1u << 16 : 0));
        ring_doorbell(device.slot, 1);
        Completion completion{};
        if (!wait(
                [&]
                {
                    process_events(status_trb, &completion);
                    return completion.done;
                }
            ))
        {
            return Status::io_error("USB control transfer timed out");
        }
        if (completion.code != code_success)
        {
            return Status::io_error("USB control transfer failed");
        }
        if (in)
        {
            for (usize i = 0; i < data.size(); ++i)
            {
                data[i] = device.descriptor[i];
            }
        }
        return Status::success();
    }

    Status get_descriptor(Device& device, u8 type, u16 length)
    {
        std::span<u8> data{device.descriptor, length};
        u8 scratch[256];
        std::span<u8> out{scratch, length};
        if (auto status = control_transfer(device, {0x80, 6, static_cast<u16>(type << 8), 0}, out); !status)
        {
            return status;
        }
        for (usize i = 0; i < length; ++i)
        {
            data[i] = scratch[i];
        }
        return Status::success();
    }

    // --- Enumeration ---
    Status enumerate(u8 port)
    {
        const auto portsc = operational_ + 0x400 + 0x10u * (port - 1);
        if (!(read32(portsc) & 1))
        {
            return Status::not_found("port has no device");
        }
        // Reset (USB2 ports need it; USB3 ports are enabled by link training).
        constexpr u32 neutral =
            (1u << 0) | (1u << 3) | (0xfu << 10) | (1u << 30) | (0xfu << 5) | (1u << 9) | (3u << 14) | (7u << 25);
        if (!(read32(portsc) & 2))
        {
            write32(portsc, (read32(portsc) & neutral) | (1u << 4));
            if (!wait([&] { return (read32(portsc) & (1u << 21)) != 0; }))
            {
                return Status::io_error("USB port reset timed out");
            }
            write32(portsc, (read32(portsc) & neutral) | (1u << 21) | (1u << 17)); // Clear PRC, CSC.
        }
        const auto state = read32(portsc);
        if (!(state & 2))
        {
            return Status::io_error("USB port did not enable");
        }
        const auto speed = static_cast<usb::Speed>((state >> 10) & 0xf);
        u32 slot = 0;
        if (auto status = command(0, 0, trb_enable_slot << 10, &slot); !status)
        {
            return status;
        }
        if (!slot || slot > slots_)
        {
            return Status::io_error("xHCI returned no usable slot");
        }
        auto& device = memory_->devices[count_];
        device = {};
        device.slot = static_cast<u8>(slot);
        device.info.port = port;
        device.info.speed = speed;
        memory_->dcbaa[slot] = little(dma(&device.output));
        init_ring(device.control);
        clear(device.input);
        word(device.input, 0, 1) = little(u32{3}); // Add slot and EP0.
        word(device.input, 1, 0) = little((u32{static_cast<u8>(speed)} << 20) | (1u << 27));
        word(device.input, 1, 1) = little(u32{port} << 16);
        const u32 packet0 = speed == usb::Speed::super ? 512 : speed == usb::Speed::high ? 64 : 8;
        auto* ep0 = &word(device.input, 2, 0);
        ep0[1] = little((3u << 1) | (4u << 3) | (packet0 << 16)); // CErr 3, control.
        const auto ring = dma(device.control.trbs) | 1;
        ep0[2] = little(static_cast<u32>(ring));
        ep0[3] = little(static_cast<u32>(ring >> 32));
        ep0[4] = little(u32{8});
        if (auto status = command(dma(&device.input), 0, (trb_address_device << 10) | (slot << 24)); !status)
        {
            return status;
        }
        count_ += 1; // control() works from here on.
        auto failed = [&](Status status)
        {
            --count_;
            return status;
        };
        if (auto status = get_descriptor(device, 1, 18); !status)
        {
            return failed(status);
        }
        device.info.vendor = static_cast<u16>(device.descriptor[8] | device.descriptor[9] << 8);
        device.info.product = static_cast<u16>(device.descriptor[10] | device.descriptor[11] << 8);
        if (auto status = get_descriptor(device, 2, 9); !status)
        {
            return failed(status);
        }
        u16 total = static_cast<u16>(device.descriptor[2] | device.descriptor[3] << 8);
        if (total > sizeof(device.descriptor))
        {
            total = sizeof(device.descriptor);
        }
        if (auto status = get_descriptor(device, 2, total); !status)
        {
            return failed(status);
        }
        device.info.configuration = device.descriptor[5];
        // The first interface with an interrupt IN endpoint.
        bool found = false;
        for (usize at = 0; at + 2 <= total && device.descriptor[at] >= 2 && !found;)
        {
            const u8 length = device.descriptor[at], type = device.descriptor[at + 1];
            if (type == 4 && length >= 9)
            {
                device.info.interface_number = device.descriptor[at + 2];
                device.info.interface_class = device.descriptor[at + 5];
                device.info.interface_subclass = device.descriptor[at + 6];
                device.info.interface_protocol = device.descriptor[at + 7];
                device.info.report_descriptor_length = 0;
            }
            // The HID descriptor (class 3): its first class descriptor is the report descriptor.
            if (type == 0x21 && length >= 9 && device.info.interface_class == 3 && device.descriptor[at + 6] == 0x22)
            {
                device.info.report_descriptor_length =
                    static_cast<u16>(device.descriptor[at + 7] | device.descriptor[at + 8] << 8);
            }
            if (type == 5 && length >= 7 && (device.descriptor[at + 2] & 0x80) && (device.descriptor[at + 3] & 3) == 3)
            {
                device.info.endpoint = device.descriptor[at + 2];
                device.info.max_packet =
                    static_cast<u16>((device.descriptor[at + 4] | device.descriptor[at + 5] << 8) & 0x7ff);
                device.info.interval = device.descriptor[at + 6];
                found = true;
            }
            at += length;
        }
        std::span<u8> none{};
        if (auto status = control_transfer(device, {0x00, 9, device.info.configuration, 0}, none); !status)
        {
            return failed(status);
        }
        return Status::success();
    }

    Status prepare(const NativeModuleContext& context)
    {
        base_ = pci_.bar(0);
        if (!base_)
        {
            return Status::unsupported("xHCI BAR0 is not a memory BAR");
        }
        bar0_ = pci_.config32(0x10);
        operational_ = base_ + read8(base_);
        runtime_ = base_ + (read32(base_ + 0x18) & ~u32{0x1f});
        doorbells_ = base_ + (read32(base_ + 0x14) & ~u32{3});
        const auto hcs1 = read32(base_ + 4);
        ports_ = static_cast<u8>(hcs1 >> 24);
        slots_ = static_cast<u8>(hcs1 & 0xff) < max_slots ? static_cast<u8>(hcs1 & 0xff) : max_slots;
        const auto hcs2 = read32(base_ + 8);
        if (((hcs2 >> 27) & 0x1f) | (((hcs2 >> 21) & 0x1f) << 5))
        {
            return Status::unsupported("xHCI wants scratchpad buffers");
        }
        context_words_ = (read32(base_ + 0x10) & 4) ? 16 : 8;

        if (auto status = halt_reset(); !status)
        {
            return status;
        }
        const unsigned bits = (read32(base_ + 0x10) & 1) ? 64 : 32;
        auto allocation = native_module_dma_allocate_coherent(context, sizeof(Memory), native_module_dma_mask(bits));
        if (!allocation)
        {
            return allocation.status();
        }
        buffer_ = allocation.value();
        memory_ = new (buffer_.cpu) Memory{};
        return {};
    }

    DmaCoherentBuffer buffer_{};
    Memory* memory_{};
    os::drivers::pci::Function pci_{};
    uptr base_{0}, operational_{0}, runtime_{0}, doorbells_{0};
    u8 ports_{0}, slots_{0};
    usize context_words_{8};
    usize event_index_{0};
    u32 event_cycle_{1};
    usize count_{0};
    Status report_failure_{};
    u32 bar0_{};
    bool running_{};
};

Xhci host;

Status shutdown(ModuleShutdownPhase phase)
{
    return host.shutdown(phase);
}

Status init(NativeModuleContext& context)
{
    if (auto status = native_module_register_shutdown(context, shutdown); !status)
    {
        return status;
    }
    if (auto status = host.initialize(context); !status)
    {
        return status;
    }
    const auto published = native_module_publish_device(
        context,
        ModuleDeviceClass::generic,
        os::drivers::usb::host_device,
        os::drivers::usb::host_interface,
        static_cast<usb::Host*>(&host)
    );
    return published ? published : host.unwind(published);
}
} // namespace

OK_NATIVE_MODULE("xhci", "1", init, nullptr);
