// Polled xHCI 1.2. Disable Slot fences all interfaces of a physical device.
// Class transfers share the event ring with port and interrupt completions.

#include <ok/arch/clock.hpp>
#include <ok/core/module_services.hpp>
#include "../module_lifecycle.hpp"
#include "../pci/pci.hpp"
#include "../virtio/io.hpp"
#include "../virtio/poll.hpp"
#include "audio.hpp"
#include "mass_storage.hpp"

#include <new>

namespace
{
using namespace ok;
namespace vio = os::drivers::virtio;
namespace usb = os::drivers::usb;
using vio::little;

constexpr u64 timeout_ns = 1'000'000'000;
constexpr usize ring_size = 32; // TRBs per transfer/command ring, the last is the link.
constexpr usize event_ring_size = 256;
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
    trb_reset_endpoint = 14,
    trb_stop_endpoint = 15,
    trb_set_dequeue = 16,
    trb_transfer_event = 32,
    trb_command_completion = 33,
    trb_port_change = 34,
    trb_host_controller = 37,
};

constexpr u32 code_success = 1, code_stall = 6, code_short_packet = 13, code_context_state = 19,
              code_event_ring_full = 21;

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

struct alignas(512) Ring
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

struct alignas(64) Pipe
{
    Ring ring{};
    alignas(64) u64 streams[8]{};
    u8 dci{};
};

struct Device
{
    Device* owner{};
    u32 used{};
    usb::Route route{};
    usb::Hub hub{};
    u8 highest{1}, protocol{}, serial{};
    u8 child[15]{};
    Pipe pipes[4]{};
    alignas(4096) u8 bounce[4096]{};
    alignas(64) u8 answer[128]{}; // A UAS status that comes while data still moves.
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
    alignas(2048) u8 descriptor[usb::Configuration::limit]{};
};

struct alignas(4096) Memory
{
    usb::IsoRing audio[2]{};
    u64 dcbaa[max_slots + 1]{};
    alignas(64) Ring command{};
    alignas(4096) Trb events[event_ring_size]{};
    alignas(64) EventSegment segment{};
    Device devices[usb::max_devices]{};

    alignas(64) u64 scratch[8]{};
    alignas(4096) u8 pages[8][4096]{};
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
        context_ = context;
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

        running_ = booting_ = true;
        // Only boot drives the same steps to completion in a loop.
        for (usize port = 1; port <= ports_ && !late_; ++port)
        {
            probe(static_cast<u8>(port), now_ns());
            finish_boot_request();
            for (auto& device : memory_->devices)
            {
                if (device.slot && !device.owner && !device.live && !late_ && !device.retry_at && !has_children(device))
                {
                    disable(device);
                    finish_boot_request();
                }
            }
        }
        // Discover downstream functions before the seat and sound service bind.
        for (usize pass = 0; pass < 5 && !late_; ++pass)
        {
            bool changed = false;
            for (auto& hub : memory_->devices)
            {
                if (!hub.live || !hub.hub.ports || hub.route.depth != pass)
                {
                    continue;
                }
                changed = true;
                if (!delay_ms(2 * hub.hub.delay + 100))
                {
                    reject(hub);
                    continue;
                }
                for (u8 i = 0; i < hub.hub.ports && hub.live && !late_; ++i)
                {
                    scan_child(hub, i, now_ns());
                    finish_boot_request();
                }
            }
            if (!changed)
            {
                break;
            }
        }
        booting_ = false;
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
        if (phase == ModuleShutdownPhase::stop && (stopped_ || closing_))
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
                for (auto& entry : disks_)
                {
                    if (!entry.disk || !attached(entry.index, entry.generation))
                    {
                        continue;
                    }
                    if (entry.disk->sealed())
                    {
                        closing_ = true;
                    }
                    else if (!entry.disk->eject() && log_)
                    {
                        // A failure here would keep the root from its seal. The disk
                        // keeps the status, and the storage seal reports it.
                        log_(context_, "disk flush failed at shutdown");
                    }
                }
                // The disk below the filesystem seal keeps the controller until disk_sealed().
                return closing_ ? Status{} : finish();
        }
        return Status::unsupported();
    }

    // The seal ended the last disk after the producers had stopped.
    Status disk_sealed()
    {
        return closing_ && !stopped_ ? finish() : Status{};
    }

    bool enter() override
    {
        return !gate_.test_and_set(std::memory_order_acquire);
    }

    void leave() override
    {
        gate_.clear(std::memory_order_release);
    }

    Status service() override
    {
        if (!running_ || closing_)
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
        for (usize i = 0; i < std::size(disks_); ++i)
        {
            auto& e = disks_[i];
            if (e.disk && !e.pinned && !attached(e.index, e.generation) && withdraw_disk(i))
            {
                e.disk = nullptr;
            }
        }
        for (auto& device : memory_->devices)
        {
            if (device.slot && !device.owner && !device.live && now >= device.retry_at && !has_children(device))
            {
                disable(device);
                return Status::would_block();
            }
        }
        if (now >= next_hub_)
        {
            next_hub_ = now + 2'000'000;
            for (usize n = 0; n < std::size(children_); ++n)
            {
                const auto index = cursor_;
                cursor_ = (cursor_ + 1) % std::size(children_);
                auto& child = children_[index];
                if (child.parent && child.parent->live && now >= child.after)
                {
                    scan_child(*child.parent, child.port - 1, now);
                    if (step_ != Step::idle || late_)
                    {
                        return Status::would_block();
                    }
                    break;
                }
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
            count += device.live && !device.owner;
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
        if (!running_ || closing_)
        {
            return Status::no_device("xHCI submissions closed");
        }
        if (!this->device(index))
        {
            return Status::invalid_argument("no such USB device");
        }
        auto& device = physical(memory_->devices[index]);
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
        if (!running_ || closing_)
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
        auto& owner = physical(device);
        if (owner.used & (1u << device.dci))
        {
            return Status::unsupported();
        }
        init_ring(device.interrupt);
        clear(device.input);
        word(device.input, 0, 1) = little(u32{1} | (u32{1} << device.dci)); // Add slot and endpoint.
        copy_slot(device, owner);
        auto& slot0 = word(device.input, 1, 0);
        slot0 = little(
            (little(slot0) & ~(0x1fu << 27)) | (u32{owner.highest > device.dci ? owner.highest : device.dci} << 27)
        );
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
        if (!running_ || closing_)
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

    Status finish()
    {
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
        for (usize steps = 0; step_ != Step::idle && steps < 16 * (1u << 22); ++steps)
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
    static bool wait(Predicate&& predicate, u64 patience = timeout_ns)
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
            if (!now || limit.expired(now.value()) || now.value() - start.value() > patience)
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
        if (type == trb_transfer_event)
        {
            if ((control >> 24) != active_->slot || ((control >> 16) & 31) != 1)
            {
                return false;
            }
            return parameter == wanted_
                   || ((parameter == setup_trb_ || (data_trb_ && parameter == data_trb_)) && code != code_success
                       && code != code_short_packet);
        }
        return parameter == wanted_ && (step_ == Step::enable || (control >> 24) == active_->slot);
    }

    u32 event_control(usize index)
    {
        wmb();
        return little(*reinterpret_cast<volatile u32*>(&memory_->events[index].control));
    }

    struct Bulk
    {
        u64 trb{};
        u32 status{};
        u8 slot{}, dci{};

        u32 code() const
        {
            return status >> 24;
        }

        bool good() const
        {
            return code() == code_success || code() == code_short_packet;
        }
    };

    Bulk* pending(u64 trb, u32 control)
    {
        for (auto& b : bulk_)
        {
            if (b.trb && b.trb == trb && b.slot == control >> 24 && b.dci == ((control >> 16) & 31))
            {
                return &b;
            }
        }
        return nullptr;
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
                    if (device.live && device.used && !device.interrupt_running)
                    {
                        reject(device);
                    }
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
            else if (auto* bulk = type == trb_transfer_event ? pending(parameter, control) : nullptr)
            {
                bulk->status = status;
                bulk->trb = 0;
            }
            else if (
                type == trb_transfer_event && data_trb_ && parameter == data_trb_ && status >> 24 == code_short_packet
            )
            {
                short_data_ = true;
            }
            else if (matches(type, parameter, control, status >> 24))
            {
                completion_ = {type, true, status >> 24, control};
            }
            else if (type == trb_transfer_event)
            {
                if (!sound_.event(
                        static_cast<u8>(control >> 24),
                        static_cast<u8>((control >> 16) & 31),
                        parameter,
                        status
                    ))
                {
                    interrupt_complete(
                        static_cast<u8>(control >> 24),
                        static_cast<u8>((control >> 16) & 0x1f),
                        parameter,
                        status
                    );
                }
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
        packet,
        evaluate,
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
        polls_ = 0;
        deadline_ = now_ns() + timeout_ns;
        wanted_ = wanted;
        completion_ = {type};
    }

    void command(Device& device, Step step, u64 parameter, u32 type, u8 endpoint = 0, u32 stream = 0)
    {
        const auto control = (type << 10) | (u32{endpoint} << 16) | (u32{device.slot} << 24);
        begin(device, step, enqueue(memory_->command, parameter, stream << 16, control), trb_command_completion);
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

    void copy_slot(Device& device, Device& source)
    {
        for (usize i = 0; i < 3; ++i)
        {
            word(device.input, 1, i) = word(source.output, 0, i);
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
        short_data_ = false;
        data_trb_ = 0;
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
        setup_trb_ = enqueue(device.control, packet, 8, (trb_setup << 10) | (1u << 6) | (transfer_type << 16));
        if (length)
        {
            data_trb_ = enqueue(
                device.control,
                dma(device.descriptor),
                static_cast<u32>(length),
                (trb_data << 10) | (in ? (1u << 16) | 4 : 0)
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

    static Device& physical(Device& device)
    {
        return device.owner ? *device.owner : device;
    }

    bool has_children(const Device& parent) const
    {
        for (auto& d : memory_->devices)
        {
            if (d.slot && d.info.port > ports_ && children_[255 - d.info.port].parent == &parent)
            {
                return true;
            }
        }
        return false;
    }

    bool connected_port(u8 port) const override
    {
        if (!running_)
        {
            return false;
        }
        for (usize depth = 0; port > ports_; ++depth)
        {
            if (depth >= 5 || 255u - port >= std::size(children_))
            {
                return false;
            }
            const auto& c = children_[255 - port];
            if (!c.parent || !c.parent->live || !c.up)
            {
                return false;
            }
            port = c.parent->info.port;
        }
        if (!port)
        {
            return false;
        }
        const auto state = read32(port_register(port));
        return (state & (connected | enabled | connection_change | 8)) == (connected | enabled);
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
            if (device.owner)
            {
                continue;
            }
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

    void retire(Device& device)
    {
        auto& root = physical(device);
        for (auto& member : memory_->devices)
        {
            if (&physical(member) != &root)
            {
                continue;
            }
            member.live = member.interrupt_running = false;
            member.ready_count = 0;
        }
        sound_.removed(root.info.generation);
        for (auto& entry : disks_)
        {
            if (entry.disk && entry.generation == root.info.generation)
            {
                entry.disk->removed();
            }
        }
    }

    void restart_input(Device& device)
    {
        // The device can hold input of its own, on an enabled SuperSpeed port too.
        reset_input_[device.info.port] = true;
        physical(device).reserved = device.info.port;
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
        for (auto& child : children_)
        {
            if (child.parent == &device)
            {
                child = {};
            }
        }
        for (auto& member : memory_->devices)
        {
            if (member.owner == &device)
            {
                member.owner = nullptr;
                member.slot = 0;
            }
        }
        sound_.released(device.info.generation);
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
        physical(device).reserved = 0;
        const auto p = device.info.port;
        if (attempts_[p] < 3)
        {
            ++attempts_[p];
        }
        retry_[p] = attempts_[p] >= 3 ? ~u64{} : polled_at_ + timeout_ns;
    }

    void probe(u8 port, u64 now)
    {
        const auto reg = port_register(port);
        auto state = read32(reg);
        if (state & 8)
        {
            write32(reg, (state & (preserve | changes)) & ~(1u << 9));
            retry_[port] = now + timeout_ns;
            return;
        }
        if (power_control_ && !(state & (1u << 9)))
        {
            if (now >= retry_[port])
            {
                write32(reg, (state & preserve) | (1u << 9));
            }
            return;
        }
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
            attempts_[port] = 0;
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
        fresh(*device, {.root = port});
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
        if (device.info.speed == usb::Speed::unknown || device.info.speed > usb::Speed::super)
        {
            reject(device);
            return;
        }
        command(device, Step::enable, 0, trb_enable_slot);
    }

    void address(Device& device)
    {
        const auto slot = device.slot;
        const auto port = device.route.root;
        const auto speed = device.info.speed;
        clear(device.output);
        memory_->dcbaa[slot] = little(dma(&device.output));
        init_ring(device.control);
        clear(device.input);
        word(device.input, 0, 1) = little(u32{3}); // Add slot and EP0.
        word(device.input, 1, 0) = little(
            device.route.path | (u32{static_cast<u8>(speed)} << 20) | (1u << 27) | (device.route.multi ? 1u << 25 : 0)
        );
        word(device.input, 1, 2) = little(u32{device.route.tt} | (u32{device.route.tt_port} << 8));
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

    Status advance(u64 now)
    {
        auto& device = *active_;
        const auto step = step_;
        const bool expired = !now || now >= deadline_ || ++polls_ >= 1u << 22;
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
        bool success = completion_.done && completion_.code == code_success && (command_pending || !short_data_);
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
                if (device.info.speed == usb::Speed::full)
                {
                    descriptor(device, Step::packet, 1, 8);
                    break;
                }
                [[fallthrough]];
            case Step::evaluate:
                descriptor(device, Step::device_descriptor, 1, 18);
                break;
            case Step::packet:
            {
                auto size = device.descriptor[7];
                if (device.descriptor[0] != 18 || device.descriptor[1] != 1
                    || (size != 8 && size != 16 && size != 32 && size != 64))
                {
                    reject(device);
                    break;
                }
                if (size == 8)
                {
                    descriptor(device, Step::device_descriptor, 1, 18);
                    break;
                }
                clear(device.input);
                word(device.input, 0, 1) = little(2u);
                word(device.input, 2, 1) = little(u32{size} << 16);
                command(device, Step::evaluate, dma(&device.input), 13);
                break;
            }
            case Step::device_descriptor:
                if (device.descriptor[0] != 18 || device.descriptor[1] != 1 || !device.descriptor[17])
                {
                    reject(device);
                    break;
                }
                device.protocol = device.descriptor[6];
                device.info.vendor = static_cast<u16>(device.descriptor[8] | device.descriptor[9] << 8);
                device.info.product = static_cast<u16>(device.descriptor[10] | device.descriptor[11] << 8);
                device.serial = device.descriptor[16];
                descriptor(device, Step::header, 2, 9);
                break;
            case Step::header:
                total_ = device.descriptor[2] | device.descriptor[3] << 8;
                if (total_ > sizeof(device.descriptor))
                {
                    reject(device);
                    break;
                }
                if (total_ < 9)
                {
                    reject(device);
                    break;
                }
                descriptor(device, Step::configuration, 2, total_);
                break;
            case Step::configuration:
                if (!config_.parse({device.descriptor, total_}, device.info.speed))
                {
                    reject(device);
                    break;
                }
                device.info.configuration = config_.value;
                transfer(device, Step::set_configuration, {0x00, 9, device.info.configuration, 0}, 0);
                break;
            case Step::set_configuration:
                device.live = true;
                device.reserved = 0;
                bind_interfaces(device);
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
                physical(device).used |= 1u << device.dci;
                if (physical(device).highest < device.dci)
                {
                    physical(device).highest = device.dci;
                }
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
        const auto scratch = ((hcs2 >> 27) & 0x1f) | (((hcs2 >> 21) & 0x1f) << 5);
        power_control_ = read32(base_ + 0x10) & 8;
        if (scratch > 8)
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
        if (scratch)
        {
            memory_->dcbaa[0] = little(dma(memory_->scratch));
            for (usize i = 0; i < scratch; ++i)
            {
                memory_->scratch[i] = little(dma(memory_->pages[i]));
            }
        }
        return {};
    }

    static void fresh(Device& device, usb::Route route)
    {
        device.info = {};
        device.route = route;
        device.hub = {};
        device.highest = 1;
        device.used = 0;
        device.dci = 0;
        device.retry_at = device.ready_head = 0;
        for (auto& p : device.pipes)
        {
            p.dci = 0;
        }
    }

    bool delay_ms(u32 ms)
    {
        const auto start = now_ns();
        return start
               && wait(
                   [&]
                   {
                       const auto now = now_ns();
                       return now >= start && now - start >= u64{ms} * 1000000;
                   }
               );
    }

    // Synchronous requests run only between class submissions.
    bool complete(Device& d, u32 also = code_success)
    {
        wait(
            [&]
            {
                process_events();
                return completion_.done;
            }
        );
        if (!completion_.done && completion_.type == trb_command_completion)
        {
            late_ = wanted_;
            late_step_ = step_;
            late_device_ = &d;
        }
        step_ = Step::idle;
        wanted_ = 0;
        if (!completion_.done || (completion_.code != code_success && completion_.code != also)
            || (completion_.type == trb_transfer_event && short_data_) || !d.live || !present(d))
        {
            reject(d);
            return false;
        }
        return true;
    }

    bool request(Device& d, usb::Setup setup, usize n = 0)
    {
        if (!d.live || !present(d) || step_ != Step::idle || late_ || n > sizeof(d.descriptor))
        {
            return false;
        }
        transfer(d, Step::control, setup, n);
        return complete(d);
    }

    // The endpoint must stop before its ring is emptied: the controller may
    // still read it. The transfers left on it never run.
    bool rewind(Device& d, Ring& ring, u8 dci, u32 stop, bool stream = false)
    {
        command(d, Step::configure, 0, stop, dci);
        // An endpoint that has already stopped refuses to stop again.
        if (!complete(d, stop == trb_stop_endpoint ? code_context_state : code_success))
        {
            return false;
        }
        init_ring(ring);
        // Our single stream has ID 1 and a plain transfer ring.
        command(d, Step::configure, dma(ring.trbs) | (stream ? 3 : 1), trb_set_dequeue, dci, stream);
        return complete(d);
    }

    bool clear_halt(Device& d, u8 endpoint)
    {
        return request(d, {2, 1, 0, endpoint});
    }

    // A single-LUN BOT device can stall GET MAX LUN. The same recovery
    // applies when an optional string descriptor is refused.
    bool optional_control(Device& d, usb::Setup setup, usize length)
    {
        if (!d.live || !present(d) || step_ != Step::idle || late_)
        {
            return false;
        }
        transfer(d, Step::control, setup, length);
        wait(
            [&]
            {
                process_events();
                return completion_.done;
            }
        );
        if (completion_.done && completion_.code == code_stall)
        {
            step_ = Step::idle;
            wanted_ = 0;
            rewind(d, d.control, 1, trb_reset_endpoint);
            return false;
        }
        const bool short_reply = short_data_;
        short_data_ = false;
        return complete(d) && (!short_reply || length > 1);
    }

    std::string_view serial(Device& d)
    {
        serial_used_ = 0;
        if (!d.serial || attempts_[d.info.port]
            || !optional_control(d, {0x80, 6, static_cast<u16>(0x300 | d.serial), 0x409}, 255) || d.descriptor[1] != 3)
        {
            return {};
        }
        for (usize i = 2; i + 1 < d.descriptor[0] && serial_used_ < sizeof(serial_); i += 2)
        {
            const auto c = usb::le16(d.descriptor + i);
            serial_[serial_used_++] = c >= 32 && c <= 126 ? static_cast<char>(c) : '?';
        }
        return {serial_, serial_used_};
    }

    bool configure(Device& d)
    {
        if (!d.live || step_ != Step::idle || late_)
        {
            return false;
        }
        command(d, Step::configure, dma(&d.input), trb_configure_endpoint);
        return complete(d);
    }

    bool setup_hub(Device& d, const usb::Interface& f)
    {
        const bool ss = d.info.speed == usb::Speed::super;
        if (d.route.depth >= 5)
        {
            return false;
        }
        const usb::Setup desc{0xa0, 6, static_cast<u16>(ss ? 0x2a00 : 0x2900), 0};
        if (f.alternate && !request(d, {1, 11, f.alternate, f.number}))
        {
            return false;
        }
        if (!request(d, desc, 7) || d.descriptor[0] < 7 || d.descriptor[0] > 12)
        {
            return false;
        }
        usize length = d.descriptor[0];
        if (!request(d, desc, length) || !d.hub.decode({d.descriptor, length}, d.info.speed, f.protocol))
        {
            return false;
        }
        if (ss && !request(d, {0x20, 12, d.route.depth, 0}))
        {
            return false;
        }
        clear(d.input);
        copy_slot(d, d);
        word(d.input, 0, 1) = little(1u);
        word(d.input, 1, 0) |= little((1u << 26) | (d.hub.multi ? 1u << 25 : 0));
        word(d.input, 1, 1) |= little(u32{d.hub.ports} << 24);
        word(d.input, 1, 2) |= little(u32{d.hub.think} << 16);
        if (!configure(d))
        {
            return false;
        }
        for (u8 i = 0; i < d.hub.ports; ++i)
        {
            usize j = 0;
            while (j < std::size(children_) && children_[j].parent)
            {
                ++j;
            }
            if (j == std::size(children_) || 255 - j <= ports_)
            {
                return false;
            }
            const auto port = static_cast<u8>(i + 1);
            if (!request(d, {0x23, 3, 8, port}))
            {
                return false;
            }
            d.child[i] = 255 - j;
            children_[j] = {&d, port, false, now_ns() + (2u * d.hub.delay + 100) * 1000000ull};
            retry_[255 - j] = attempts_[255 - j] = 0;
        }
        return true;
    }

    void scan_child(Device& parent, u8 index, u64 now)
    {
        const auto id = parent.child[index];
        auto& c = children_[255 - id];
        const auto p = c.port;
        auto status = [&] { return request(parent, {0xa3, 0, 0, p}, 4); };
        auto clear_change = [&](u16 bit) { return request(parent, {0x23, 1, bit, p}); };
        if (!status())
        {
            return;
        }
        auto state = usb::le16(parent.descriptor);
        auto change = usb::le16(parent.descriptor + 2);
        if ((state & 9) != 1 || change & 9 || (c.up && !(state & 2)))
        {
            c.up = false;
            for (auto& d : memory_->devices)
            {
                if (d.live && d.info.port == id)
                {
                    retire(d);
                }
            }
            give_up_place(id);
            retry_[id] = attempts_[id] = 0;
            if ((change & 1) && !clear_change(16))
            {
                return;
            }
            if ((change & 8) && !clear_change(19))
            {
                return;
            }
            if (state & 8)
            {
                clear_change(8);
                c.after = now + timeout_ns;
                return;
            }
        }
        if (!(state & (parent.hub.super ? 512 : 256)))
        {
            request(parent, {0x23, 3, 8, p});
            c.after = now + (2u * parent.hub.delay + 100) * 1000000ull;
            return;
        }
        if (!(state & 1) || occupied(id) || now < retry_[id])
        {
            return;
        }
        auto* d = free_device(id);
        if (!d)
        {
            return;
        }
        fresh(*d, {});
        d->info.port = id;
        d->info.generation = ++generation_;
        c.up = false;
        if (!request(parent, {0x23, 3, 4, p}))
        {
            return;
        }
        for (unsigned attempt = 0; attempt < 20; ++attempt)
        {
            if (!delay_ms(10) || !status())
            {
                break;
            }
            state = usb::le16(parent.descriptor);
            change = usb::le16(parent.descriptor + 2);
            if ((state & 9) != 1 || (change & 9))
            {
                break;
            }
            if (state & 16 || !(change & 16))
            {
                continue;
            }
            if (!clear_change(20) || !(state & 2))
            {
                break;
            }
            const auto speed = parent.hub.super ? usb::Speed::super
                               : state & 512    ? usb::Speed::low
                               : state & 1024   ? usb::Speed::high
                                                : usb::Speed::full;
            if (!parent.hub.child(parent.route, parent.slot, p, parent.info.speed, speed, d->route) || !delay_ms(10))
            {
                break;
            }
            c.up = true;
            enable(*d, static_cast<u32>(speed) << 10);
            return;
        }
        reject(*d);
    }

    void add_endpoint(Device& d, usb::Endpoint ep, u64 address, bool streams)
    {
        const auto id = ep.dci();
        const bool iso = (ep.attributes & 3) == 1;
        d.used |= 1u << id;
        if (id > d.highest)
        {
            d.highest = id;
        }
        word(d.input, 0, 1) |= little(1u | (1u << id));
        auto& slot = word(d.input, 1, 0);
        slot = little((little(slot) & 0x07ffffffu) | (u32{d.highest} << 27));
        auto* e = &word(d.input, id + 1, 0);
        const u32 interval = iso ? ep.interval - 1 + (d.info.speed == usb::Speed::full ? 3 : 0) : 0;
        e[0] = little((interval << 16) | (streams ? (1u << 15) | (1u << 10) : 0));
        const u32 kind = (ep.in() ? 4 : 0) + (iso ? 1 : 2);
        e[1] = little((u32{ep.packet} << 16) | (u32{ep.burst} << 8) | (kind << 3) | (iso ? 0u : 6u));
        e[2] = little(static_cast<u32>(address));
        e[3] = little(static_cast<u32>(address >> 32));
        e[4] = little(iso ? u32{ep.packet} * 65537 : 1024u);
    }

    // Keep the original four block aliases. Extra units use the retained
    // host interface directly, without consuming the SDK's global device table.
    bool withdraw_disk(usize i)
    {
        return !disks_[i].published || (withdraw_ && withdraw_(context_, disk_names[i]));
    }

    bool setup_disk(Device& d, usb::Pipes pipes)
    {
        if (pipes.alternate && !request(d, {1, 11, pipes.alternate, pipes.number}))
        {
            return false;
        }
        const auto name = serial(d);
        if (!d.live)
        {
            return false;
        }
        clear(d.input);
        copy_slot(d, d);
        usize n = 0;
        for (auto ep : {pipes.command, pipes.status, pipes.input, pipes.output})
        {
            if (d.used & (1u << ep.dci()))
            {
                return false;
            }
            auto& pipe = d.pipes[n++];
            pipe.dci = ep.dci();
            init_ring(pipe.ring);
            auto address = dma(pipe.ring.trbs) | 1;
            if (pipes.streams && ep.pipe != 1)
            {
                for (auto& item : pipe.streams)
                {
                    item = 0;
                }
                pipe.streams[2] = little(address | 2);
                address = dma(pipe.streams);
            }
            add_endpoint(d, ep, address, pipes.streams && ep.pipe != 1);
            if (!pipes.uas && n == 2)
            {
                break;
            }
        }
        if (!configure(d))
        {
            return false;
        }
        const usize index = &d - memory_->devices;
        usb::Units units;
        if (!pipes.uas && optional_control(d, {0xa1, 0xfe, 0, pipes.number}, 1))
        {
            units.bulk(d.descriptor[0]);
        }
        usize unit = 0;
        bool ready = false;
        for (usize i = 0; i < std::size(disks_) && unit < units.count && d.live; ++i)
        {
            auto& entry = disks_[i];
            if (entry.disk && (entry.pinned || attached(entry.index, entry.generation) || !withdraw_disk(i)))
            {
                continue;
            }
            entry.disk = nullptr;
            entry.index = index;
            entry.generation = d.info.generation;
            auto* disk = new (entry.storage) Disk{};
            if (pipes.uas && !unit)
            {
                disk->discover(*this, index, entry.generation, pipes, units);
            }
            if (!disk->probe(*this, index, entry.generation, pipes, name, units.addresses[unit++]))
            {
                continue;
            }
            entry.published = i < std::size(disk_names) && publish_
                              && publish_(
                                  context_,
                                  ModuleDeviceClass::block,
                                  disk_names[i],
                                  os::drivers::block_interface,
                                  static_cast<os::drivers::BlockDriver*>(disk)
                              );
            entry.disk = disk;
            ready = true;
            if (log_)
            {
                log_(context_, pipes.uas ? "disk=uas ready" : "disk=bot ready");
            }
        }
        return ready;
    }

    void bind_interfaces(Device& d)
    {
        const auto& first = config_.interfaces[0];
        d.info.interface_number = first.number;
        d.info.interface_class = first.kind;
        d.info.interface_subclass = first.subclass;
        d.info.interface_protocol = first.protocol;
        usb::Pipes pipes{};
        const usb::Interface* hub = nullptr;
        for (usize i = 0; i < config_.count; ++i)
        {
            const auto& f = config_.interfaces[i];
            if (f.kind == 9 && (!f.alternate || f.protocol == 2))
            {
                if (!hub || f.protocol == 2)
                {
                    hub = &f;
                }
            }
            if (f.kind == 8)
            {
                usb::Pipes candidate;
                if (candidate.select(f, d.info.speed) && (!pipes.command.address || candidate.uas))
                {
                    pipes = candidate;
                }
            }
            if (f.kind == 1)
            {
                sound_.offer(&d - memory_->devices, d.info, f);
            }
            if (f.kind != 3 || f.alternate)
            {
                continue;
            }
            for (usize j = 0; j < f.count; ++j)
            {
                const auto& ep = f.endpoints[j];
                if (!ep.in() || (ep.attributes & 3) != 3 || ep.packet > report_bytes)
                {
                    continue;
                }
                Device* member = &d;
                if (d.info.endpoint)
                {
                    member = nullptr;
                    for (auto& slot : memory_->devices)
                    {
                        if (!slot.slot && !slot.reserved)
                        {
                            member = &slot;
                            fresh(slot, d.route);
                            slot.owner = &d;
                            slot.slot = d.slot;
                            slot.live = true;
                            slot.info = d.info;
                            break;
                        }
                    }
                    if (!member)
                    {
                        break;
                    }
                }
                auto& info = member->info;
                info.interface_number = f.number;
                info.interface_class = 3;
                info.interface_subclass = f.subclass;
                info.interface_protocol = f.protocol;
                info.report_descriptor_length = f.report;
                info.endpoint = ep.address;
                info.max_packet = ep.packet;
                info.interval = ep.interval;
                break;
            }
        }
        if (hub && !setup_hub(d, *hub))
        {
            if (d.live)
            {
                reject(d);
            }
            return;
        }
        if (pipes.command.address && !setup_disk(d, pipes) && d.live)
        {
            reject(d);
        }
    }

public:
    os::drivers::BlockDriver* storage(usize slot) override
    {
        if (slot >= std::size(disks_))
        {
            return nullptr;
        }
        auto& entry = disks_[slot];
        entry.pinned = entry.disk && attached(entry.index, entry.generation);
        return entry.pinned ? entry.disk : nullptr;
    }

    bool attached(usize index, u64 generation) const
    {
        auto* info = device(index);
        return info && info->generation == generation && present(memory_->devices[index]);
    }

    usize bulk(usize index, usb::Endpoint ep, std::span<u8> bytes, bool stream, u64 patience)
    {
        auto& d = memory_->devices[index];
        auto* p = pipe(d, ep);
        if (!p || bytes.empty() || bytes.size() > sizeof(d.bounce) || !d.live || !present(d))
        {
            return usb::bulk_gone;
        }
        auto& b = bulk_[0];
        submit(b, d, *p, ep, bytes, d.bounce, stream);
        wait(
            [&]
            {
                process_events();
                return !b.trb || !d.live || !present(d);
            },
            patience
        );
        const auto left = b.status & 0xffffff;
        if (b.trb || left > bytes.size() || !d.live || !present(d) || (!b.good() && b.code() != code_stall))
        {
            return fail(d);
        }
        const auto n = receive(ep, bytes, d.bounce, left);
        if (b.good())
        {
            return n;
        }
        return rewind(d, p->ring, p->dci, trb_reset_endpoint, stream) && clear_halt(d, ep.address) ? usb::bulk_stalled
                                                                                                   : fail(d);
    }

    // The data of one UAS command and the status that ends it, in either order.
    usb::Exchange exchange(
        usize index,
        usb::Endpoint ep,
        std::span<u8> bytes,
        usb::Endpoint status,
        std::span<u8> answer,
        bool stream,
        u64 patience
    )
    {
        auto& d = memory_->devices[index];
        auto *in = pipe(d, status), *p = pipe(d, ep);
        if (!in || !p || bytes.empty() || bytes.size() > sizeof(d.bounce) || answer.size() > sizeof(d.answer) || !d.live
            || !present(d))
        {
            return {0, usb::bulk_gone};
        }
        auto &data = bulk_[0], &end = bulk_[1];
        submit(end, d, *in, status, answer, d.answer, stream);
        submit(data, d, *p, ep, bytes, d.bounce, stream);
        wait(
            [&]
            {
                process_events();
                return !end.trb || (!data.trb && !data.good()) || !d.live || !present(d);
            },
            patience
        );
        const auto unread = end.status & 0xffffff;
        if (end.trb || !end.good() || unread > answer.size() || !d.live || !present(d))
        {
            return {0, fail(d)};
        }
        // The disk is done. It will never use data that still waits here.
        if (data.trb && !rewind(d, p->ring, p->dci, trb_stop_endpoint, stream))
        {
            return {0, fail(d)};
        }
        const auto left = data.status & 0xffffff;
        const bool moved = !data.trb && data.good();
        data.trb = 0;
        if ((moved && left > bytes.size()) || !present(d))
        {
            return {0, fail(d)};
        }
        return {moved ? receive(ep, bytes, d.bounce, left) : 0, receive(status, answer, d.answer, unread)};
    }

    // Reset recovery of the Bulk-Only Transport: the class request, then both
    // endpoints from a clean start on either side of the cable.
    bool reset_storage(usize index, const usb::Pipes& pipes)
    {
        auto& d = memory_->devices[index];
        if (!request(d, {0x21, 255, 0, pipes.number}))
        {
            return false;
        }
        clear(d.input);
        copy_slot(d, d);
        for (auto ep : {pipes.input, pipes.output})
        {
            auto* p = pipe(d, ep);
            if (!p || !rewind(d, p->ring, p->dci, trb_stop_endpoint) || !clear_halt(d, ep.address))
            {
                return false;
            }
            // Only an endpoint that is dropped and added loses its data toggle.
            word(d.input, 0, 0) |= little(1u << p->dci);
            add_endpoint(d, ep, dma(p->ring.trbs) | 1, false);
        }
        return configure(d);
    }

    // Only the boot can wait for a disk that spins up. Later the seat would stand still.
    bool pause()
    {
        return booting_ && delay_ms(100);
    }

    decltype(&native_module_publish_device) publish_{};
    decltype(&native_module_withdraw_device) withdraw_{};
    decltype(&native_module_log) log_{};

private:
    static Pipe* pipe(Device& d, usb::Endpoint ep)
    {
        for (auto& p : d.pipes)
        {
            if (p.dci && p.dci == ep.dci())
            {
                return &p;
            }
        }
        return nullptr;
    }

    void submit(Bulk& b, Device& d, Pipe& p, usb::Endpoint ep, std::span<u8> bytes, u8* bounce, bool stream)
    {
        if (!ep.in())
        {
            __builtin_memcpy(bounce, bytes.data(), bytes.size());
        }
        b = {0, 0, d.slot, p.dci};
        b.trb = enqueue(p.ring, dma(bounce), static_cast<u32>(bytes.size()), (trb_normal << 10) | 32 | 4);
        write32(doorbells_ + 4u * d.slot, (stream ? 65536u : 0) | p.dci);
    }

    static usize receive(usb::Endpoint ep, std::span<u8> bytes, const u8* bounce, usize left)
    {
        const auto n = bytes.size() - left;
        if (ep.in())
        {
            __builtin_memcpy(bytes.data(), bounce, n);
        }
        return n;
    }

    usize fail(Device& d)
    {
        for (auto& b : bulk_)
        {
            b.trb = 0;
        }
        reject(d);
        return usb::bulk_gone;
    }

    using Disk = usb::Disk<Xhci>;

    struct Publication
    {
        Disk* disk{};
        bool pinned{}, published{};
        usize index{};
        u64 generation{};
        alignas(Disk) u8 storage[sizeof(Disk)]{};
    };

    static constexpr std::string_view disk_names[]{"usb-block0", "usb-block1", "usb-block2", "usb-block3"};
    Publication disks_[usb::disk_slots]{};

    struct Child
    {
        Device* parent{};
        u8 port{};
        bool up{};
        u64 after{};
    };

    Child children_[64]{};
    usize cursor_{};
    u64 next_hub_{}, setup_trb_{}, data_trb_{};
    Bulk bulk_[2]{};
    u32 polls_{};
    u8 attempts_[256]{};
    char serial_[32]{};
    usize serial_used_{};
    bool booting_{}, short_data_{}, power_control_{}, controls_published_{}, playback_published_{};
    usb::Configuration config_{};
    NativeModuleContext context_{};
    std::atomic_flag gate_{};
    usb::Sound<Xhci> sound_{*this};

public:
    Status unload()
    {
        if (!stopped_)
        {
            if (auto status = shutdown(ModuleShutdownPhase::stop); !status)
            {
                return status;
            }
            if (auto status = disk_sealed(); !status)
            {
                return status;
            }
        }
        if (auto s = pci_.restore_window(); !s)
        {
            return s;
        }
        for (usize i = 0; i < std::size(disks_); ++i)
        {
            if (disks_[i].disk)
            {
                if (disks_[i].pinned || !withdraw_disk(i))
                {
                    return Status::busy();
                }
                disks_[i].disk = nullptr;
            }
        }
        if (controls_published_)
        {
            if (auto s = withdraw_(context_, "usb-audio"); !s)
            {
                return s;
            }
            controls_published_ = false;
        }
        if (playback_published_)
        {
            if (auto s = withdraw_(context_, "pc-sound0"); !s)
            {
                return s;
            }
            playback_published_ = false;
        }
        if (memory_)
        {
            if (auto s = native_module_dma_free_coherent(buffer_); !s)
            {
                return s;
            }
            memory_ = nullptr;
        }
        return withdraw_(context_, usb::host_device);
    }

    bool bind_sound(audio::PlaybackDevice* fallback) override
    {
        if (!publish_)
        {
            return false;
        }
        controls_published_ = publish_(
                                  context_,
                                  ModuleDeviceClass::generic,
                                  "usb-audio",
                                  os::drivers::sound::controls_interface,
                                  static_cast<os::drivers::sound::Controls*>(&sound_)
        )
                                  .ok();
        playback_published_ = sound_.bind(fallback)
                              && publish_(
                                  context_,
                                  ModuleDeviceClass::audio,
                                  "pc-sound0",
                                  audio::playback_interface,
                                  static_cast<audio::PlaybackDevice*>(&sound_)
                              );
        return playback_published_;
    }

    u64 address(const void* p) const
    {
        return dma(p);
    }

    void kick(u8 slot, u8 dci)
    {
        ring_doorbell(slot, dci);
    }

    void poll_sound()
    {
        if (running_)
        {
            process_events();
        }
    }

    usb::IsoRing* open_stream(const usb::Stream& stream, u8& slot)
    {
        auto& d = memory_->devices[stream.index];
        auto& f = stream.format;
        auto ep = stream.ep;
        if (step_ != Step::idle || late_ || !attached(stream.index, stream.generation) || (d.used & (1u << ep.dci())))
        {
            return nullptr;
        }
        if (f.clock)
        {
            auto id = static_cast<u16>(f.control | (f.clock << 8));
            if (f.writable_clock)
            {
                d.descriptor[0] = 0x80;
                d.descriptor[1] = 0xbb;
                d.descriptor[2] = d.descriptor[3] = 0;
                if (!request(d, {0x21, 1, 256, id}, 4))
                {
                    return nullptr;
                }
            }
            if (!request(d, {0xa1, 1, 256, id}, 4) || usb::le16(d.descriptor) != 48000 || usb::le16(d.descriptor + 2))
            {
                return nullptr;
            }
        }
        if (!request(d, {1, 11, f.alternate, f.number}))
        {
            return nullptr;
        }
        if (!f.clock && ep.frequency)
        {
            d.descriptor[0] = 0x80;
            d.descriptor[1] = 0xbb;
            d.descriptor[2] = 0;
            if (!request(d, {0x22, 1, 256, ep.address}, 3))
            {
                return nullptr;
            }
        }
        auto& ring = memory_->audio[ep.in()];
        for (auto& trb : ring.ring)
        {
            trb = {};
        }
        clear(d.input);
        copy_slot(d, d);
        add_endpoint(d, ep, dma(ring.ring) | 1, false);
        if (!configure(d))
        {
            return nullptr;
        }
        slot = d.slot;
        return &ring;
    }

    bool close_stream(const usb::Stream& stream)
    {
        if (!attached(stream.index, stream.generation))
        {
            return false;
        }
        auto& d = memory_->devices[stream.index];
        if (step_ != Step::idle || late_)
        {
            reject(d);
            return false;
        }
        const auto mask = 1u << stream.ep.dci();
        clear(d.input);
        copy_slot(d, d);
        word(d.input, 0, 0) = little(mask);
        word(d.input, 0, 1) = little(1u);
        d.used &= ~mask;
        while (d.highest > 1 && !(d.used & (1u << d.highest)))
        {
            --d.highest;
        }
        auto& slot = word(d.input, 1, 0);
        slot = little((little(slot) & 0x07ffffffu) | (u32{d.highest} << 27));
        return configure(d) && request(d, {1, 11, 0, stream.format.number});
    }

private:
    DmaCoherentBuffer buffer_{};
    Memory* memory_{};
    Pci pci_{};
    u32 bar0_{};
    bool running_{}, uncertain_{}, stopped_{}, closing_{};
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
            host.publish_ = native_module_publish_device;
            host.withdraw_ = native_module_withdraw_device;
            host.log_ = native_module_log;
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

Status exit(NativeModuleContext&)
{
    return host.unload();
}
} // namespace

OK_NATIVE_MODULE("xhci", "1", init, exit);
