// Native module "virtio-input": up to four Virtio input devices (keyboard,
// mouse or tablet) that nobody has claimed, published as "virtio-input0" to
// "virtio-input3" with the kernel's input interface (ok/display/device.hpp).
// A tablet's X and Y ranges come from its configuration space.
// The kernel rescue console keeps the first keyboard and mouse of a virt
// board; the transport skips devices whose status is already set.
//
// Virtio 1.2 section 5.8. Virtio input events already use the evdev
// type/code/value numbering of ok/uapi/input.h, so they pass through
// unchanged. The device needs a posted buffer per event and QEMU drops an
// event that finds none, so completed buffers are reposted as soon as the
// events arrive: by the interrupt handler or during recovery
// by poll() (virtio_input_queue.hpp). seat0 reads the events from the
// driver's staging ring through poll().

#include <ok/core/module_abi.hpp>
#include <ok/display/device.hpp>
#include <ok/interrupt/platform.hpp>
#include <ok/smp/lock.hpp>
#include <ok/uapi/input.h>
#include "../virtio/dma_queue.hpp"
#include "../virtio/transport.hpp"
#include "loss.hpp"
#include "virtio_input_queue.hpp"

namespace
{
using namespace ok;
namespace vio = os::drivers::virtio;

constexpr u32 virtio_input_device = 18;
// QEMU's virtio-input event queue holds 64 buffers; the staging ring keeps
// four queues' worth of events between two seat0 service passes.
constexpr u16 queue_size = 64;
constexpr usize staging_capacity = 256;
constexpr usize max_devices = 4;
constexpr u8 config_select = 0, config_subsel = 1, config_size = 2, config_data = 8;
constexpr u8 select_event_bits = 0x11, select_abs_info = 0x12;
constexpr usize max_axes = 2; // OK_INPUT_ABS_X, OK_INPUT_ABS_Y

using Event = os::drivers::input_detail::Event;

struct alignas(4096) Queue
{
    vio::Ring<queue_size> ring{};
    alignas(64) Event events[queue_size]{};
};

class VirtioInput final : public display::InputDevice
{
public:
    Status initialize(const NativeModuleContext& context, usize instance)
    {
        if (claimed_)
        {
            return Status::busy("Virtio input still claimed");
        }
        if (!discovered_)
        {
            if (auto status = vio::discover(transport_, virtio_input_device, instance); !status)
            {
                return status;
            }
            discovered_ = true;
        }
        claimed_ = true;
        if (auto status = vio::reset(transport_); !status)
        {
            return status;
        }
        if (auto status = queue_.allocate(context); !status)
        {
            return status;
        }
        capabilities_ = used_ = 0;
        if (auto status = vio::negotiate(transport_); !status)
        {
            return fail(status);
        }
        // Event types the device reports, read before DRIVER_OK (a configuration
        // write after it raises a configuration-change notification).
        for (u16 type = 0; type < 4; ++type)
        {
            transport_.config8(config_subsel, static_cast<u8>(type));
            transport_.config8(config_select, select_event_bits);
            if (transport_.config8(config_size))
            {
                capabilities_ |= 1u << type;
            }
        }
        if (capabilities_ & (1u << OK_INPUT_TYPE_ABS))
        {
            for (u16 code = 0; code < max_axes; ++code)
            {
                read_axis(code);
            }
        }
        transport_.config8(config_select, 0);
        queue_->ring.available.flags = vio::little(u16{1}); // Polled: no interrupts.
        for (u16 index = 0; index < queue_size; ++index)
        {
            queue_->ring.descriptors[index] = {
                vio::little(vio::physical(&queue_->events[index])),
                vio::little(u32{sizeof(Event)}),
                vio::little(vio::descriptor_write),
                0
            };
            queue_->ring.available.ring[index] = vio::little(index);
        }
        if (auto status =
                transport_.setup(0, queue_size, queue_->ring.descriptors, &queue_->ring.available, &queue_->ring.used);
            !status)
        {
            return fail(status);
        }
        available_ = queue_size;
        vio::barrier();
        queue_->ring.available.index = vio::little(available_);
        vio::barrier();
        os::drivers::pci::commit_probe(transport_);
        transport_.status(transport_.status() | vio::status_driver_ok);
        transport_.notify(0);
        ready_ = true;
        return Status::success();
    }

    u32 capabilities() const override
    {
        return capabilities_;
    }

    Result<display::InputAxis> axis(u16 code) const override
    {
        if (code >= max_axes || axes_[code].minimum >= axes_[code].maximum)
        {
            return Status::not_found("the Virtio input device has no such absolute axis");
        }
        return axes_[code];
    }

    Status activate() override
    {
        // Retire both staged and device-side input before the next holder.
        const QueueLock::Guard guard(lock_);
        if (!ready_)
        {
            return Status::no_device("Virtio input is not ready");
        }
        staging_.discard();
        static_cast<void>(harvest(display::InputOrigin::poll));
        staging_.discard();
        loss_.clear(staging_.dropped());
        return Status::success();
    }

    usize poll(std::span<display::InputSample> out) override
    {
        if (!ready_)
        {
            return 0;
        }
        // Recover one ring of missed completions. Only the handler reads a bound ISR.
        {
            const QueueLock::Guard guard(lock_);
            if (harvest(display::InputOrigin::poll).moved && !interrupt_bound_)
            {
                static_cast<void>(transport_.acknowledge());
            }
        }
        if (!interrupt_bound_ && interrupt::platform_irqs_started())
        {
            attach_interrupt();
        }
        const QueueLock::Guard guard(lock_);
        if (loss_.reported != staging_.dropped() && loss_.can_report(out.size()))
        {
            // A full staging ring contains only records from before the loss.
            staging_.count_drop(staging_.size());
            staging_.discard();
        }
        usize count = loss_.emit(staging_.dropped(), out);
        os::drivers::input_detail::Staged event{};
        while (count < out.size() && staging_.pop(event))
        {
            out[count++] = event;
        }
        return count;
    }

    Status check(bool published)
    {
        const QueueLock::Guard guard(lock_);
        if (published != claimed_ || ready_ != claimed_ || (claimed_ && (!queue_ || transport_.status() != 15)))
        {
            return Status::unsupported("Virtio input owner is not ready");
        }
        return {};
    }

    Status stop()
    {
        {
            const QueueLock::Guard guard(lock_);
            ready_ = false;
        }
        // Removal can wait for a bottom half that needs the queue lock.
        Status result{};
        if (interrupt_bound_)
        {
            result = interrupt::unbind_input_irq(irq_);
            if (result)
            {
                interrupt_bound_ = false;
            }
        }
        if (claimed_)
        {
            if (auto status = vio::reset(transport_); !status)
            {
                return result ? status : result;
            }
            claimed_ = false;
        }
        return result;
    }

    Status reset()
    {
        if (auto status = stop(); !status)
        {
            return status;
        }
        if (os::drivers::pci::rollback_probe(transport_))
        {
            discovered_ = false;
        }
        return queue_.release();
    }

private:
    // struct virtio_input_absinfo: min, max, fuzz, flat, res (le32 each). An
    // axis the device does not have answers size 0 and stays empty.
    void read_axis(u16 code)
    {
        transport_.config8(config_subsel, static_cast<u8>(code));
        transport_.config8(config_select, select_abs_info);
        if (transport_.config8(config_size) < 20)
        {
            return;
        }
        auto word = [this](u32 index)
        {
            u32 value = 0;
            for (u32 byte = 0; byte < 4; ++byte)
            {
                value |= u32{transport_.config8(config_data + index * 4 + byte)} << (8 * byte);
            }
            return value;
        };
        axes_[code] = {static_cast<i32>(word(0)), static_cast<i32>(word(1)), word(4)};
    }

    // Once the kernel's interrupt service runs, a used-buffer notification
    // raises the device's line: the interrupt ends the kernel's idle wait and
    // its next step drains the queue (seat0's service pass), so input reaches a
    // poll or blocked read without waiting for a tick. Without a line the
    // queue is drained on the tick.
    void attach_interrupt()
    {
        auto line = transport_.interrupt_line();
        if (line)
        {
            const auto status = interrupt::bind_input_irq(
                irq_,
                line.value().line,
                line.value().trigger,
                {lock_, enable, harvest_after_enable}
            );
            interrupt_bound_ = status.ok();
        }
    }

    static void enable(interrupt::InputIrq& binding)
    {
        auto& device = static_cast<VirtioInput&>(binding.device());
        device.transport_.enable_interrupts();
        device.queue_->ring.available.flags = 0;
        vio::barrier();
    }

    static void harvest_after_enable(interrupt::InputIrq& binding)
    {
        auto& device = static_cast<VirtioInput&>(binding.device());
        static_cast<void>(device.harvest(display::InputOrigin::poll));
    }

    static interrupt::InputCount serve_interrupt(interrupt::InputIrq& binding)
    {
        auto& device = static_cast<VirtioInput&>(binding.device());
        const QueueLock::Guard guard(device.lock_);
        static_cast<void>(device.transport_.acknowledge());
        return {device.ready_ ? device.harvest(display::InputOrigin::interrupt).added : 0};
    }

    os::drivers::input_detail::Harvest harvest(display::InputOrigin origin)
    {
        const auto before = staging_.dropped();
        const auto result = os::drivers::input_detail::harvest<
            queue_size>(queue_->ring, queue_->events, used_, available_, staging_, origin, [] { vio::barrier(); });
        if (before != staging_.dropped())
        {
            loss_.note(before, origin);
        }
        if (result.moved)
        {
            vio::barrier();
            transport_.notify(0);
        }
        return result;
    }

    Status fail(Status status)
    {
        transport_.status(transport_.status() | vio::status_failed);
        return status;
    }

    using QueueLock = smp::RankedSpinLock<smp::LockRank::device>;
    QueueLock lock_{};
    vio::Transport transport_{};
    vio::DmaQueue<Queue> queue_{};
    u16 available_{0}, used_{0};
    os::drivers::input_detail::Staging<staging_capacity> staging_{};
    u32 capabilities_{0};
    os::drivers::input_detail::Loss loss_{};
    display::InputAxis axes_[max_axes]{};
    interrupt::InputIrq irq_{*this, &VirtioInput::serve_interrupt};
    bool interrupt_bound_{false};
    bool claimed_{false}, discovered_{false};
    bool ready_{false};
};

VirtioInput devices[max_devices]{};
constexpr std::string_view names[max_devices]{"virtio-input0", "virtio-input1", "virtio-input2", "virtio-input3"};
usize published = 0;

Status shutdown(ModuleShutdownPhase phase)
{
    Status result{};
    switch (phase)
    {
        case ModuleShutdownPhase::capability:
        case ModuleShutdownPhase::preflight:
            if (!published || published > max_devices)
            {
                return Status::unsupported("Virtio input inventory is missing");
            }
            for (usize i = 0; i < max_devices; ++i)
            {
                if (auto status = devices[i].check(i < published); !status)
                {
                    return status;
                }
            }
            return {};
        case ModuleShutdownPhase::stop:
            for (auto& device : devices)
            {
                if (auto status = device.stop(); !status && result)
                {
                    result = status;
                }
            }
            return result;
    }
    return Status::unsupported();
}

Status init(NativeModuleContext& context)
{
    if (auto status = native_module_register_shutdown(context, shutdown); !status)
    {
        return status;
    }
    if (auto status = arch::initialize_clock(); !status)
    {
        return status;
    }
    for (usize index = 0; index < max_devices; ++index)
    {
        // Each instance takes the next unclaimed device: the ones taken before
        // it already have a status.
        auto status = devices[index].initialize(context, 0);
        if (!status && status.code() == StatusCode::not_found && published)
        {
            break;
        }
        if (status)
        {
            status = native_module_publish_device(
                context,
                ModuleDeviceClass::input,
                names[index],
                display::input_interface,
                static_cast<display::InputDevice*>(&devices[index])
            );
        }
        if (!status)
        {
            // The loader withdraws what was published; stop every device
            // before its queue memory is released.
            for (usize started = 0; started <= index; ++started)
            {
                if (auto reset = devices[started].reset(); !reset)
                {
                    status = reset;
                }
            }
            published = 0;
            return status;
        }
        ++published;
    }
    return Status::success();
}

Status exit(NativeModuleContext& context)
{
    for (usize index = published; index > 0; --index)
    {
        if (auto status = native_module_withdraw_device(context, names[index - 1]); !status)
        {
            return status;
        }
        if (auto reset = devices[index - 1].reset(); !reset)
        {
            return reset;
        }
    }
    published = 0;
    return Status::success();
}
} // namespace

OK_NATIVE_MODULE("virtio-input", "1", init, exit);
