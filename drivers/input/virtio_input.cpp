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
#include "../module_lifecycle.hpp"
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
        auto status =
            queue_.claim(context, transport_, [&] { return vio::discover(transport_, virtio_input_device, instance); });
        if (!status)
        {
            return status;
        }
        claimed_ = true;
        staging_.restart();
        for (auto& axis : axes_)
        {
            axis = {};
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
            u8 bytes{};
            if (!select(select_event_bits, static_cast<u8>(type)) || !read_size(bytes))
            {
                return fail(Status::fault("invalid Virtio input configuration"));
            }
            if (bytes)
            {
                capabilities_ |= 1u << type;
            }
        }
        if (capabilities_ & (1u << OK_INPUT_TYPE_ABS))
        {
            for (u16 code = 0; code < max_axes; ++code)
            {
                if (!read_axis(code))
                {
                    return fail(Status::fault("invalid Virtio input axis configuration"));
                }
            }
        }
        if (!transport_.configuration().write8(config_select, 0))
        {
            return fail(Status::fault("Virtio input configuration unavailable"));
        }
        queue_->ring.available.flags = vio::little(u16{1}); // Polled: no interrupts.
        for (u16 index = 0; index < queue_size; ++index)
        {
            queue_->ring.descriptors[index] = {
                vio::little(queue_.address(&queue_->events[index])),
                vio::little(u32{sizeof(Event)}),
                vio::little(vio::descriptor_write),
                0
            };
            queue_->ring.available.ring[index] = vio::little(index);
        }
        if (auto status = transport_.setup_dma(
                0,
                queue_size,
                queue_.address(queue_->ring.descriptors),
                queue_.address(&queue_->ring.available),
                queue_.address(&queue_->ring.used)
            );
            !status)
        {
            return fail(status);
        }
        available_ = queue_size;
        vio::barrier();
        queue_->ring.available.index = vio::little(available_);
        vio::barrier();
        if (!vio::start_device(transport_) || !transport_.notify(0))
        {
            return fail(Status::fault("Virtio input activation failed"));
        }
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
        if (staging_.retired())
        {
            return Status::fault("Invalid Virtio input queue");
        }
        loss_.clear(staging_.dropped());
        loss_pending_ = false;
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
        if (loss_pending_)
        {
            loss_pending_ = false;
            staging_.lose_event(0);
            report_loss();
            return 0;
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
        if (staging_.retired() || published != claimed_ || ready_ != claimed_
            || (claimed_ && (!queue_ || transport_.status() != 15)))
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
        if (interrupt_bound_)
        {
            if (auto status = interrupt::unbind_input_irq(irq_); !status)
            {
                return status;
            }
            interrupt_bound_ = false;
        }
        if (claimed_)
        {
            if (auto status = vio::reset_device(transport_); !status)
            {
                return status;
            }
            claimed_ = false;
        }
        return {};
    }

    Status reset()
    {
        if (auto status = stop(); !status)
        {
            return status;
        }
        if (auto status = queue_.restore(transport_); !status)
        {
            return status;
        }
        return {};
    }

private:
    bool select(u8 selector, u8 subsel)
    {
        const auto config = transport_.configuration();
        return config.write8(config_subsel, subsel) && config.write8(config_select, selector);
    }

    bool read_size(u8& bytes)
    {
        const auto config = transport_.configuration();
        std::array<u8, 1> size{};
        if (!config.load(config_size, size))
        {
            return false;
        }
        bytes = size[0];
        return !bytes || (bytes <= 128 && config.contains(config_data, bytes));
    }

    // An absent axis answers size zero. A present one has five le32 fields.
    bool read_axis(u16 code)
    {
        if (!select(select_abs_info, static_cast<u8>(code)))
        {
            return false;
        }

        struct Axis
        {
            bool valid{};
            std::array<u32, 5> words{};
            bool operator==(const Axis&) const = default;
        } axis;

        const auto config = transport_.configuration();
        auto sample = [&]
        {
            Axis result;
            u8 bytes{};
            result.valid = read_size(bytes) && (!bytes || (bytes >= 20 && config.load(config_data, result.words)));
            return result;
        };
        if (!config.snapshot(axis, sample) || !axis.valid)
        {
            return false;
        }
        const auto& words = axis.words;
        axes_[code] = {static_cast<i32>(words[0]), static_cast<i32>(words[1]), words[4]};
        return true;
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
            loss_pending_ = true;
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
    bool claimed_{false}, loss_pending_{};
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
    return os::drivers::DriverModule<shutdown>::load(
        context,
        [&]() -> Status
        {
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
                    return status;
                }
                ++published;
            }
            return Status::success();
        },
        []
        {
            // The loader withdraws partial publications.
            Status result{};
            for (auto& device : devices)
            {
                if (auto status = device.reset(); !status && result)
                {
                    result = status;
                }
            }
            published = 0;
            return result;
        }
    );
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
