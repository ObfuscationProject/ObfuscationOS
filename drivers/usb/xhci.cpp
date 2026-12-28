// Native module "xhci": a polled xHCI host controller driver (xHCI 1.2) for
// QEMU's qemu-xhci on the PCI profiles. At init it resets the controller,
// sets up the command ring and one event ring, resets every connected root
// port, enables a slot for each device, addresses it, reads its device and
// configuration descriptors, selects the first interface with an interrupt IN
// endpoint and sets the configuration. It publishes the result as "xhci0"
// (os.usb.host.v8, drivers/usb/usb.hpp); class drivers issue their own class
// requests and start interrupt transfers through it. Their service calls
// retire disconnected slots and enumerate replacement devices.
//
// Limits: root-hub devices only (no hubs), one interrupt IN endpoint per
// device, no isochronous or bulk
// endpoints. Completions are polled from the event ring.

#include <ok/arch/clock.hpp>
#include <ok/core/module_services.hpp>
#include "../module_lifecycle.hpp"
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
constexpr usize event_budget = 16;
constexpr usize port_budget = 8;
constexpr usize max_slots = 8;
constexpr usize report_bytes = 64;
constexpr usize in_flight = 4, spares = 8, buffers = in_flight + spares;

enum : u32
{
    trb_normal = 1,
    trb_setup = 2,
    trb_data = 3,
    trb_status = 4,
    trb_link = 6,
    trb_enable_slot = 9,
    trb_disable_slot = 10,
    trb_address_device = 11,
    trb_configure_endpoint = 12,
    trb_transfer_event = 32,
    trb_command_completion = 33,
    trb_port_change = 34,
    trb_host_controller = 37,
};

constexpr u32 code_success = 1, code_short_packet = 13, code_event_ring_full = 21;

constexpr u32 connected = 1, enabled = 2, reset = 1u << 4, connection_change = 1u << 17, reset_change = 1u << 21;
constexpr u32 changes = 0x7fu << 17;
constexpr u32 preserve = (1u << 9) | (3u << 14) | (7u << 25); // Power, indicators and wake enables.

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
    u8 reserved{0}; // Port that gets this entry back after an input reset.
    bool live{false}, interrupt_running{false};
    u64 retry_at{0};
    alignas(64) ContextBlock output{};
    alignas(64) ContextBlock input{};
    alignas(64) Ring control{};
    alignas(64) Ring interrupt{};
    alignas(64) u8 reports[buffers][report_bytes]{};
    u64 outstanding[buffers]{};
    usize ready_head{0}, ready_count{0}, spare_count{0};
    u8 ready[buffers]{}, ready_length[buffers]{}, spare[spares]{};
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

struct Registers
{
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
};

template <typename Io = Registers, typename Pci = os::drivers::pci::Function>
class Xhci final : public usb::Host
{
    static u32 read32(uptr address)
    {
        return Io::read32(address);
    }

    static void write32(uptr address, u32 value)
    {
        Io::write32(address, value);
    }

public:
    Status initialize(const NativeModuleContext& context)
    {
        if (memory_ || uncertain_ || pci_.pending_window())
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
        // Charge the PCI transaction until the coherent allocation takes over.
        auto prepared = os::drivers::start_driver<os::drivers::StartupCharge::provisional>(
            context,
            [&] { return pci_.configure_bars([&] { return prepare(context); }); },
            [&]
            {
                if (uncertain_ || pci_.pending_window())
                {
                    return Status::io_error("xHCI probe rollback incomplete");
                }
                return Status{};
            }
        );
        if (!prepared)
        {
            if (memory_)
            {
                return unwind(prepared);
            }
            return prepared;
        }
        if (auto status = pci_.command(0x406); !status)
        {
            return unwind(status);
        }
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
        // Only boot drives the same steps to completion in a loop.
        for (usize port = 1; port <= ports_ && !late_; ++port)
        {
            probe(static_cast<u8>(port), now_ns());
            finish_boot_request();
            for (auto& device : memory_->devices)
            {
                if (device.slot && !device.live && !late_ && !device.retry_at)
                {
                    disable(device);
                    finish_boot_request();
                }
            }
        }
        return Status::success();
    }

    Status unwind(Status failure)
    {
        running_ = false;
        // A failed reset keeps both the charge and the module image alive.
        if (!memory_ || uncertain_)
        {
            return Status::busy("xHCI rollback unavailable");
        }
        // Decode may be off on retry. Retire MMIO before restoring any BAR.
        if (operational_)
        {
            if (auto status = halt_reset(); !status)
            {
                return status;
            }
            operational_ = runtime_ = doorbells_ = 0;
        }
        if (base_)
        {
            if (auto status = pci_.disable(); !status)
            {
                return status;
            }
            if (auto status = pci_.restore_window(); !status)
            {
                return status;
            }
            base_ = 0;
        }
        if (auto status = native_module_dma_free_coherent(buffer_); !status)
        {
            return status;
        }
        memory_ = nullptr;
        buffer_ = {};
        return failure.code() == StatusCode::not_found ? Status::io_error("xHCI publication failed") : failure;
    }

    Status shutdown(ModuleShutdownPhase phase)
    {
        if (phase == ModuleShutdownPhase::stop && stopped_)
        {
            return {};
        }
        if (!running_ || uncertain_)
        {
            return Status::unsupported("xHCI is inactive");
        }
        // Live requests may still select another function on the shared PCI ports.
        if (phase != ModuleShutdownPhase::capability
            && (pci_.config32(0x10) != bar0_ || ((bar0_ & 4) && pci_.config32(0x14))
                || (pci_.config32(4) & 0x406) != 0x406 || (pci_.config32(8) >> 8) != 0x0c0330))
        {
            return Status::unsupported("xHCI PCI ownership changed");
        }
        if (!base_ || pci_.bar(0) != base_ || operational_ != base_ + Io::read8(base_)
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
                if (auto status = halt_reset(); !status)
                {
                    return status;
                }
                if (auto status = pci_.disable(); !status)
                {
                    return status;
                }
                stopped_ = true;
                return {};
        }
        return Status::unsupported();
    }

    Status service() override
    {
        if (!running_)
        {
            return Status::no_device("xHCI submissions closed");
        }
        process_events();
        const auto now = polled_at_ = now_ns();
        // Keep detecting detach even if a command never completes.
        for (auto& device : memory_->devices)
        {
            if (device.live && !present(device))
            {
                retire(device);
                scan_ = true;
            }
        }
        if (step_ != Step::idle)
        {
            return advance(now);
        }
        if (late_)
        {
            return Status::would_block();
        }
        for (auto& device : memory_->devices)
        {
            if (device.slot && !device.live && now >= device.retry_at)
            {
                disable(device);
                return Status::would_block();
            }
        }
        if (scan_ || !now || now >= scan_at_)
        {
            scan_ = false;
            scan_at_ = now + 10'000'000;
            remaining_ports_ = ports_;
        }
        for (usize i = 0; i < port_budget && remaining_ports_; ++i)
        {
            --remaining_ports_;
            const auto port = next_port_;
            next_port_ = port == ports_ ? 1 : port + 1;
            probe(port, now);
            if (step_ != Step::idle)
            {
                return Status::would_block();
            }
            if (scan_)
            {
                break;
            }
        }
        return Status::success();
    }

    u64 generation() const override
    {
        return generation_;
    }

    bool returning(u8 port) const override
    {
        if (!running_)
        {
            return false;
        }
        for (const auto& device : memory_->devices)
        {
            if (device.reserved && device.reserved == port)
            {
                return true;
            }
        }
        return false;
    }

    void discard(usize index, DiscardReason reason) override
    {
        if (device(index))
        {
            auto& device = memory_->devices[index];
            if (reason == DiscardReason::stale_input)
            {
                restart_input(device);
            }
            else
            {
                reject(device);
            }
        }
    }

    usize device_count() const override
    {
        if (!running_)
        {
            return 0;
        }
        usize count = 0;
        for (const auto& device : memory_->devices)
        {
            count += device.live;
        }
        return count;
    }

    const usb::DeviceInfo* device(usize index) const override
    {
        return running_ && index < usb::max_devices && memory_->devices[index].live ? &memory_->devices[index].info
                                                                                    : nullptr;
    }

    Status control(usize index, const usb::Setup& setup, std::span<u8> data) override
    {
        if (!running_)
        {
            return Status::no_device("xHCI submissions closed");
        }
        if (!this->device(index))
        {
            return Status::invalid_argument("no such USB device");
        }
        auto& device = memory_->devices[index];
        if (data.size() > sizeof(device.descriptor) || !present(device))
        {
            return Status::invalid_argument("invalid USB control request");
        }
        if (step_ != Step::idle || late_)
        {
            return Status::busy();
        }
        class_data_ = data;
        if (!(setup.request_type & 0x80))
        {
            for (usize i = 0; i < data.size(); ++i)
            {
                device.descriptor[i] = data[i];
            }
            class_data_ = {};
        }
        transfer(device, Step::control, setup, data.size());
        return Status::success();
    }

    Status start_interrupt(usize index) override
    {
        if (!running_)
        {
            return Status::no_device("xHCI submissions closed");
        }
        if (!this->device(index))
        {
            return Status::invalid_argument("no such USB device");
        }
        auto& device = memory_->devices[index];
        if (step_ != Step::idle || late_ || device.interrupt_running)
        {
            return Status::busy();
        }
        if (!present(device))
        {
            return Status::no_device("USB device disconnected");
        }
        if (!(device.info.endpoint & 0x0f) || !device.info.max_packet)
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
        command(device, Step::configure, dma(&device.input), trb_configure_endpoint);
        return Status::success();
    }

    Result<usize> interrupt(usize index, std::span<u8> report) override
    {
        if (!running_)
        {
            return Status::no_device("xHCI submissions closed");
        }
        if (!this->device(index))
        {
            return Status::invalid_argument("no such USB device");
        }
        auto& device = memory_->devices[index];
        if (!present(device))
        {
            scan_ = true;
            return Status::no_device("USB device disconnected");
        }
        if (!device.ready_count)
        {
            return usize{0};
        }
        const usize length = device.ready_length[device.ready_head] < report.size()
                                 ? device.ready_length[device.ready_head]
                                 : report.size();
        const auto buffer = device.ready[device.ready_head];
        for (usize i = 0; i < length; ++i)
        {
            report[i] = device.reports[buffer][i];
        }
        device.ready_head = (device.ready_head + 1) % buffers;
        if (device.ready_count > spares)
        {
            if (!post(device, buffer))
            {
                return Status::fault("USB report transfer still owned");
            }
            ring_doorbell(device.slot, device.dci);
        }
        else
        {
            device.spare[device.spare_count++] = buffer;
        }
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
            uncertain_ = true;
            if (auto status = pci_.disable_bus_master(); !status)
            {
                return status;
            }
            return Status::io_error("xHCI did not halt");
        }
        write32(operational_, 2);
        if (!wait([&] { return (read32(operational_) & 2) == 0 && (read32(operational_ + 4) & (1u << 11)) == 0; }))
        {
            uncertain_ = true;
            if (auto status = pci_.disable_bus_master(); !status)
            {
                return status;
            }
            return Status::io_error("xHCI did not reset");
        }

        return {};
    }

    void finish_boot_request()
    {
        os::drivers::detail::PollLimit limit{now_ns()};
        while (step_ != Step::idle)
        {
            process_events();
            polled_at_ = now_ns();
            advance(limit.expired(polled_at_) ? 0 : polled_at_);
        }
    }

    // --- Registers (little-endian MMIO) ---
    static void write64(uptr address, u64 value)
    {
        write32(address, static_cast<u32>(value));
        write32(address + 4, static_cast<u32>(value >> 32));
    }

    static u64 now_ns()
    {
        const auto now = arch::monotonic_nanoseconds();
        return now ? now.value() : 0;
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
        u32 type{trb_command_completion};
        bool done{false};
        u32 code{0};
        u32 control{0};
    };

    bool matches(u32 type, u64 parameter, u32 control, u32 code) const
    {
        if (!wanted_ || completion_.done || type != completion_.type)
        {
            return false;
        }
        // An EP0 error can identify the setup or data TRB instead of status.
        return parameter == wanted_
               || (type == trb_transfer_event && (control >> 24) == active_->slot && ((control >> 16) & 0x1f) == 1
                   && code != code_success && code != code_short_packet);
    }

    u32 event_control(usize index)
    {
        wmb();
        return little(*reinterpret_cast<volatile u32*>(&memory_->events[index].control));
    }

    // A continuously replenished ring must still yield to the seat.
    void process_events()
    {
        bool consumed = false;
        for (usize count = 0; count < event_budget; ++count)
        {
            auto& event = memory_->events[event_index_];
            const auto control = event_control(event_index_);
            if ((control & 1) != event_cycle_)
            {
                break;
            }
            wmb();
            const auto parameter = little(event.parameter);
            const auto status = little(event.status);
            const auto type = (control >> 10) & 0x3f;
            if (type == trb_port_change)
            {
                scan_ = true;
            }
            else if (type == trb_host_controller && status >> 24 == code_event_ring_full)
            {
                // Nobody polled for long and events are gone. Which transfers
                // completed is unknown: every running endpoint starts afresh.
                for (auto& device : memory_->devices)
                {
                    if (device.interrupt_running)
                    {
                        restart_input(device);
                    }
                }
                scan_ = true;
            }
            else if (type == trb_command_completion && late_ && parameter == late_)
            {
                // The command ring stays idle until ownership is known.
                if (status >> 24 == code_success)
                {
                    if (late_step_ == Step::enable && (control >> 24) <= slots_)
                    {
                        late_device_->slot = static_cast<u8>(control >> 24);
                    }
                    else if (late_step_ == Step::disable)
                    {
                        release(*late_device_);
                    }
                }
                late_ = 0;
                scan_ = true;
            }
            else if (matches(type, parameter, control, status >> 24))
            {
                completion_ = {type, true, status >> 24, control};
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

    static usize packet_length(const Device& device)
    {
        return device.info.max_packet < report_bytes ? device.info.max_packet : report_bytes;
    }

    bool post(Device& device, u8 buffer)
    {
        const auto next = dma(&device.interrupt.trbs[device.interrupt.index]);
        for (auto address : device.outstanding)
        {
            if (address == next || device.outstanding[buffer])
            {
                reject(device);
                scan_ = true;
                return false;
            }
        }
        device.outstanding[buffer] = enqueue(
            device.interrupt,
            dma(device.reports[buffer]),
            static_cast<u32>(packet_length(device)),
            (trb_normal << 10) | (1u << 5) | (1u << 2)
        );
        return true;
    }

    void post_interrupts(Device& device)
    {
        for (auto& address : device.outstanding)
        {
            address = 0;
        }
        device.spare_count = 0;
        for (u8 i = in_flight; i < buffers; ++i)
        {
            device.spare[device.spare_count++] = i;
        }
        for (u8 i = 0; i < in_flight; ++i)
        {
            if (!post(device, i))
            {
                return;
            }
        }
        device.interrupt_running = true;
        ring_doorbell(device.slot, device.dci);
    }

    void interrupt_complete(u8 slot, u8 dci, u64 trb, u32 status)
    {
        for (auto& device : memory_->devices)
        {
            if (device.slot != slot || device.dci != dci || !device.interrupt_running)
            {
                continue;
            }
            if (!present(device))
            {
                device.interrupt_running = false;
                scan_ = true;
                return;
            }
            const auto code = status >> 24;
            if (code != code_success && code != code_short_packet)
            {
                // The endpoint may have halted: no doorbell runs it again.
                reject(device);
                scan_ = true;
                return;
            }
            // A ring address identifies a transfer only while it is outstanding.
            u8 index = 0;
            while (index < buffers && device.outstanding[index] != trb)
            {
                ++index;
            }
            const auto length = packet_length(device);
            const auto remaining = status & 0xffffff;
            if (!trb || index == buffers || device.ready_count == buffers || remaining > length)
            {
                reject(device);
                scan_ = true;
                return;
            }
            device.outstanding[index] = 0;
            if (remaining < length)
            {
                const auto tail = (device.ready_head + device.ready_count++) % buffers;
                device.ready[tail] = index;
                device.ready_length[tail] = static_cast<u8>(length - remaining);
                // Keep the completed buffer until HID drains it. With
                // no spare, interrupt() will replenish this transfer.
                if (!device.spare_count)
                {
                    return;
                }
                index = device.spare[--device.spare_count];
            }
            if (!post(device, index))
            {
                return;
            }
            ring_doorbell(device.slot, device.dci);
            return;
        }
    }

    enum class Step : u8
    {
        idle,
        reset_port,
        enable,
        address,
        device_descriptor,
        header,
        configuration,
        set_configuration,
        control,
        configure,
        disable
    };

    void begin(Device& device, Step step, u64 wanted, u32 type)
    {
        active_ = &device;
        step_ = step;
        deadline_ = now_ns() + timeout_ns;
        wanted_ = wanted;
        completion_ = {type};
    }

    void command(Device& device, Step step, u64 parameter, u32 type)
    {
        const auto control = (type << 10) | (u32{device.slot} << 24);
        begin(device, step, enqueue(memory_->command, parameter, 0, control), trb_command_completion);
        ring_doorbell(0, 0);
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
    void transfer(Device& device, Step step, const usb::Setup& setup, usize length)
    {
        const bool in = setup.request_type & 0x80;
        if (in)
        {
            // A short descriptor must not inherit data from the previous device.
            for (usize i = 0; i < length; ++i)
            {
                device.descriptor[i] = 0;
            }
        }
        const u64 packet = u64{setup.request_type} | (u64{setup.request} << 8) | (u64{setup.value} << 16)
                           | (u64{setup.index} << 32) | (u64{length} << 48);
        const u32 transfer_type = !length ? 0 : in ? 3 : 2;
        enqueue(device.control, packet, 8, (trb_setup << 10) | (1u << 6) | (transfer_type << 16));
        if (length)
        {
            enqueue(
                device.control,
                dma(device.descriptor),
                static_cast<u32>(length),
                (trb_data << 10) | (in ? 1u << 16 : 0)
            );
        }
        const auto status_trb =
            enqueue(device.control, 0, 0, (trb_status << 10) | (1u << 5) | ((!length || !in) ? 1u << 16 : 0));
        begin(device, step, status_trb, trb_transfer_event);
        ring_doorbell(device.slot, 1);
    }

    void descriptor(Device& device, Step step, u16 type, usize length)
    {
        transfer(device, step, {0x80, 6, static_cast<u16>(type << 8), 0}, length);
    }

    // --- Enumeration ---
    uptr port_register(u8 port) const
    {
        return operational_ + 0x400 + 0x10u * (port - 1);
    }

    bool present(const Device& device) const
    {
        return connected_port(device.info.port);
    }

    bool connected_port(u8 port) const override
    {
        if (!running_)
        {
            return false;
        }
        const auto state = read32(port_register(port));
        return (state & (connected | enabled | connection_change)) == (connected | enabled);
    }

    bool occupied(u8 port) const
    {
        for (const auto& device : memory_->devices)
        {
            if (device.slot && device.info.port == port)
            {
                return true;
            }
        }
        return false;
    }

    Device* free_device(u8 port)
    {
        usize used = 0;
        Device* free = nullptr;
        for (auto& device : memory_->devices)
        {
            if (device.slot || (device.reserved && device.reserved != port))
            {
                ++used;
            }
            else if (device.reserved)
            {
                return &device; // Its slot is still free: other ports count it as used.
            }
            else if (!free)
            {
                free = &device;
            }
        }
        return used < slots_ ? free : nullptr;
    }

    static void retire(Device& device)
    {
        device.live = device.interrupt_running = false;
        device.ready_count = 0;
    }

    void restart_input(Device& device)
    {
        // The device can hold input of its own, on an enabled SuperSpeed port too.
        reset_input_[device.info.port] = true;
        device.reserved = device.info.port;
        retire(device);
    }

    void give_up_place(u8 port)
    {
        for (auto& device : memory_->devices)
        {
            if (device.reserved == port)
            {
                device.reserved = 0;
            }
        }
    }

    void release(Device& device)
    {
        memory_->dcbaa[device.slot] = 0;
        device.slot = 0;
    }

    void disable(Device& device)
    {
        // Disable Slot stops every endpoint. Its completion on our single
        // event ring fences both DMA and earlier transfer events.
        command(device, Step::disable, 0, trb_disable_slot);
    }

    void reject(Device& device)
    {
        retire(device);
        device.reserved = 0;
        retry_[device.info.port] = polled_at_ + timeout_ns;
    }

    void probe(u8 port, u64 now)
    {
        const auto reg = port_register(port);
        auto state = read32(reg);
        // CSC survives a disconnect and reconnect between polls.
        if ((state & connection_change) && occupied(port))
        {
            scan_ = true;
            return;
        }
        if (state & changes)
        {
            write32(reg, state & (preserve | changes));
        }
        if (!(state & connected) || (state & connection_change))
        {
            retry_[port] = 0;
            reset_input_[port] = false;
            give_up_place(port);
        }
        auto* device = free_device(port);
        if (!device || !(state & connected) || occupied(port) || now < retry_[port])
        {
            return;
        }
        state = read32(reg);
        if ((state & (connected | connection_change)) != connected)
        {
            scan_ = true;
            return;
        }
        device->info = {};
        device->info.port = port;
        device->info.generation = ++generation_;
        device->retry_at = 0;
        device->ready_head = 0;
        // A retry on an enabled USB2 port must also reset the device address.
        if (reset_input_[port] || !(state & enabled) || ((state >> 10) & 0xf) < 4)
        {
            begin(*device, Step::reset_port, 0, 0);
            write32(reg, (state & preserve) | reset);
            return;
        }
        enable(*device, state);
    }

    void enable(Device& device, u32 state)
    {
        device.info.speed = static_cast<usb::Speed>((state >> 10) & 0xf);
        command(device, Step::enable, 0, trb_enable_slot);
    }

    void address(Device& device)
    {
        const auto slot = device.slot;
        const auto port = device.info.port;
        const auto speed = device.info.speed;
        clear(device.output);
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
        command(device, Step::address, dma(&device.input), trb_address_device);
    }

    static void parse_configuration(Device& device, usize total)
    {
        device.info.configuration = device.descriptor[5];
        // The first interface with an interrupt IN endpoint.
        bool found = false;
        for (usize at = 0; at + 2 <= total && device.descriptor[at] >= 2 && !found;)
        {
            const u8 length = device.descriptor[at], type = device.descriptor[at + 1];
            if (length > total - at)
            {
                break;
            }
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
    }

    Status advance(u64 now)
    {
        auto& device = *active_;
        const auto step = step_;
        const bool expired = !now || now >= deadline_;
        if (step == Step::reset_port)
        {
            const auto reg = port_register(device.info.port);
            const auto state = read32(reg);
            if ((state & (connected | connection_change)) == connected)
            {
                if (state & reset_change)
                {
                    write32(reg, state & (preserve | reset_change));
                    if (state & enabled)
                    {
                        reset_input_[device.info.port] = false;
                        enable(device, state);
                        return Status::would_block();
                    }
                }
                else if (!expired)
                {
                    return Status::would_block();
                }
            }
            step_ = Step::idle;
            report_failure_ = Status::io_error("USB port reset failed");
            reject(device);
            scan_ = true;
            return Status::would_block();
        }

        const bool command_pending = completion_.type == trb_command_completion;
        const bool connected_now = step == Step::disable || present(device);
        if (!completion_.done && !expired && (connected_now || command_pending))
        {
            return Status::would_block();
        }
        if (!completion_.done && command_pending)
        {
            late_ = wanted_;
            late_device_ = &device;
            late_step_ = step;
        }
        wanted_ = 0;
        step_ = Step::idle;
        bool success = completion_.done && completion_.code == code_success;
        if (success && step == Step::enable)
        {
            const auto slot = completion_.control >> 24;
            success = slot && slot <= slots_;
            if (success)
            {
                device.slot = static_cast<u8>(slot);
            }
        }
        if (!success || !connected_now)
        {
            report_failure_ = !connected_now     ? Status::no_device("USB device disconnected")
                              : completion_.done ? Status::io_error("xHCI request failed")
                                                 : Status::io_error("xHCI request timed out");
            if (step == Step::disable)
            {
                device.reserved = 0;
                device.retry_at = now + timeout_ns;
            }
            else if (step == Step::control || step == Step::configure)
            {
                // Never reuse EP0 after an unresolved transfer.
                if (!completion_.done)
                {
                    reject(device);
                }
                class_data_ = {};
                return report_failure_;
            }
            else
            {
                reject(device);
            }
            return Status::would_block();
        }
        switch (step)
        {
            case Step::enable:
                address(device);
                break;
            case Step::address:
                descriptor(device, Step::device_descriptor, 1, 18);
                break;
            case Step::device_descriptor:
                device.info.vendor = static_cast<u16>(device.descriptor[8] | device.descriptor[9] << 8);
                device.info.product = static_cast<u16>(device.descriptor[10] | device.descriptor[11] << 8);
                descriptor(device, Step::header, 2, 9);
                break;
            case Step::header:
                total_ = device.descriptor[2] | device.descriptor[3] << 8;
                if (total_ > sizeof(device.descriptor))
                {
                    total_ = sizeof(device.descriptor);
                }
                if (total_ < 9)
                {
                    reject(device);
                    break;
                }
                descriptor(device, Step::configuration, 2, total_);
                break;
            case Step::configuration:
                parse_configuration(device, total_);
                transfer(device, Step::set_configuration, {0x00, 9, device.info.configuration, 0}, 0);
                break;
            case Step::set_configuration:
                device.live = true;
                device.reserved = 0;
                return Status::success();
            case Step::disable:
                release(device);
                scan_ = true;
                break;
            case Step::control:
                for (usize i = 0; i < class_data_.size(); ++i)
                {
                    class_data_[i] = device.descriptor[i];
                }
                class_data_ = {};
                return Status::success();
            case Step::configure:
                post_interrupts(device);
                return Status::success();
            default:
                break;
        }
        return Status::would_block();
    }

    Status prepare(const NativeModuleContext& context)
    {
        base_ = pci_.bar(0);
        if (!base_)
        {
            return Status::unsupported("xHCI BAR0 is not a memory BAR");
        }
        bar0_ = pci_.config32(0x10);
        operational_ = base_ + Io::read8(base_);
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
    Pci pci_{};
    u32 bar0_{};
    bool running_{}, uncertain_{}, stopped_{};
    Step step_{Step::idle};
    Device* active_{nullptr};
    Completion completion_{};
    u64 wanted_{0}, deadline_{0};
    usize total_{0};
    std::span<u8> class_data_{};
    u8 next_port_{1}, remaining_ports_{0};
    uptr base_{0}, operational_{0}, runtime_{0}, doorbells_{0};
    u8 ports_{0}, slots_{0};
    usize context_words_{8};
    usize event_index_{0};
    u32 event_cycle_{1};
    bool scan_{true};
    u64 polled_at_{0}, scan_at_{0}, generation_{0};
    u64 retry_[256]{};
    bool reset_input_[256]{};
    u64 late_{0};
    Step late_step_{Step::idle};
    Device* late_device_{nullptr};
    Status report_failure_{};
};

Xhci<> host;

Status shutdown(ModuleShutdownPhase phase)
{
    return host.shutdown(phase);
}

Status init(NativeModuleContext& context)
{
    return os::drivers::DriverModule<shutdown>::load(
        context,
        [&]() -> Status
        {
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
    );
}
} // namespace

OK_NATIVE_MODULE("xhci", "1", init, nullptr);
