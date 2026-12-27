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
// events arrive: by the interrupt handler once the device has a line, else
// by poll() (virtio_input_queue.hpp). seat0 reads the events from the
// driver's staging ring through poll().

#include <ok/core/module_abi.hpp>
#include <ok/display/device.hpp>
#include <ok/uapi/input.h>
#include "../virtio/transport.hpp"
#include "loss.h"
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

Queue queues[max_devices]{}; // .bss, one per device.

class VirtioInput final : public display::InputDevice
{
public:
    explicit VirtioInput(Queue& queue)
        : ring_(queue.ring)
        , events_(queue.events)
    {
    }

    Status initialize(usize instance)
    {
        if (auto status = vio::discover(transport_, virtio_input_device, instance); !status)
        {
            return status;
        }
        claimed_ = true;
        if (auto status = arch::initialize_clock(); !status)
        {
            return status;
        }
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
        ring_.available.flags = vio::little(u16{1}); // Polled: no interrupts.
        for (u16 index = 0; index < queue_size; ++index)
        {
            ring_.descriptors[index] = {
                vio::little(vio::physical(&events_[index])),
                vio::little(u32{sizeof(Event)}),
                vio::little(vio::descriptor_write),
                0
            };
            ring_.available.ring[index] = vio::little(index);
        }
        if (auto status = transport_.setup(0, queue_size, ring_.descriptors, &ring_.available, &ring_.used); !status)
        {
            return fail(status);
        }
        available_ = queue_size;
        vio::barrier();
        ring_.available.index = vio::little(available_);
        if (!vio::start_device(transport_))
        {
            return fail(Status::fault("Virtio device rejected DRIVER_OK"));
        }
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
        lock_queue();
        if (!ready_)
        {
            unlock_queue();
            return Status::no_device("Virtio input is not ready");
        }
        staging_.discard();
        static_cast<void>(harvest_locked());
        staging_.discard();
        marker_ = false;
        const bool retired = staging_.retired();
        unlock_queue();
        return retired ? Status::no_device("Virtio input queue retired") : Status::success();
    }

    usize poll(std::span<display::InputRecord> out) override
    {
        if (!ready_)
        {
            return 0;
        }
        if (!interrupt_attempted_ && interrupt::platform_irqs_started())
        {
            attach_interrupt();
        }
        lock_queue();
        // An empty staging ring may precede a pending interrupt.
        if (!interrupt_bound_ || !staging_.size())
        {
            if (harvest_locked() && !interrupt_bound_)
            {
                static_cast<void>(transport_.acknowledge());
            }
        }
        if (staging_.take_loss())
        {
            marker_ = true;
            unlock_queue();
            report_loss();
            return 0;
        }
        usize count = 0;
        if (marker_ && !out.empty())
        {
            out[count++] = {OK_INPUT_TYPE_SYN, OS_INPUT_SYN_DROPPED, static_cast<i32>(staging_.dropped())};
            marker_ = false;
        }
        os::drivers::input_detail::Staged event{};
        while (count < out.size() && staging_.pop(event))
        {
            out[count++] = {event.type, event.code, event.value};
        }
        unlock_queue();
        return count;
    }

    // Stops a device this instance claimed (an unclaimed transport has no registers).
    Status reset()
    {
        if (interrupt_bound_)
        {
            if (auto status = interrupt::unbind_platform_irq(line_.line, &VirtioInput::serve_interrupt, this); !status)
            {
                return status;
            }
            interrupt_bound_ = false;
        }
        ready_ = false;
        if (claimed_)
        {
            if (auto status = vio::reset_device(transport_); !status)
            {
                return status;
            }
        }
        claimed_ = false;
        return Status::success();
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
        interrupt_attempted_ = true;
        auto line = transport_.interrupt_line();
        if (!line)
        {
            return;
        }
        if (!interrupt::bind_platform_irq(line.value().line, line.value().trigger, &VirtioInput::serve_interrupt, this))
        {
            return;
        }
        line_ = line.value();
        transport_.enable_interrupts();
        ring_.available.flags = 0;
        vio::barrier();
        interrupt_bound_ = true;
    }

    // The top half: acknowledge, then take every completed event and give
    // its buffer back.
    static void serve_interrupt(void* context, interrupt::IrqLine)
    {
        auto& device = *static_cast<VirtioInput*>(context);
        static_cast<void>(device.transport_.acknowledge());
        if (device.ready_)
        {
            device.lock_queue();
            static_cast<void>(device.harvest_locked());
            device.unlock_queue();
        }
    }

    void lock_queue()
    {
        // The top half can run on another CPU. Both callers have local IRQs masked.
        while (harvesting_.exchange(1, std::memory_order_acquire))
        {
        }
    }

    void unlock_queue()
    {
        harvesting_.store(0, std::memory_order_release);
    }

    usize harvest_locked()
    {
        const auto moved = os::drivers::input_detail::harvest<queue_size>(
            ring_,
            events_,
            used_,
            available_,
            staging_,
            [] { vio::barrier(); }
        );
        if (moved)
        {
            vio::barrier();
            transport_.notify(0);
        }
        return moved;
    }

    Status fail(Status status)
    {
        transport_.status(transport_.status() | vio::status_failed);
        return status;
    }

    vio::Transport transport_{};
    vio::Ring<queue_size>& ring_;
    Event* events_;
    u16 available_{0}, used_{0};
    std::atomic<u32> harvesting_{};
    os::drivers::input_detail::Staging<staging_capacity> staging_{};
    u32 capabilities_{0};
    display::InputAxis axes_[max_axes]{};
    interrupt::PlatformLine line_{};
    bool interrupt_attempted_{false}, interrupt_bound_{false};
    bool marker_{};
    bool claimed_{false};
    bool ready_{false};
};

VirtioInput devices[max_devices]{
    VirtioInput{queues[0]},
    VirtioInput{queues[1]},
    VirtioInput{queues[2]},
    VirtioInput{queues[3]}
};
constexpr std::string_view names[max_devices]{"virtio-input0", "virtio-input1", "virtio-input2", "virtio-input3"};
usize published = 0;

Status start(NativeModuleContext& context)
{
    for (usize index = 0; index < max_devices; ++index)
    {
        // Each instance takes the next unclaimed device: the ones taken before
        // it already have a status.
        auto status = devices[index].initialize(0);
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
}

Status stop()
{
    Status result{};
    // One stalled reset must not leave the other queues running.
    for (auto& device : devices)
    {
        if (auto status = device.reset(); !status)
        {
            result = status;
        }
    }
    return result;
}

Status init(NativeModuleContext& context)
{
    return vio::start_module(context, [&] { return start(context); }, stop);
}

Status exit(NativeModuleContext& context)
{
    if (auto status = stop(); !status)
    {
        return status;
    }
    while (published)
    {
        if (auto status = native_module_withdraw_device(context, names[published - 1]); !status)
        {
            return status;
        }
        --published;
    }
    return Status::success();
}
} // namespace

OK_NATIVE_MODULE("virtio-input", "1", init, exit);
