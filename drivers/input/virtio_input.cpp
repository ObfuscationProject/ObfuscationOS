// Native module "virtio-input": up to two Virtio input devices (keyboard,
// mouse or tablet) that nobody has claimed, published as "virtio-input0" and
// "virtio-input1" with the kernel's input interface (ok/display/device.hpp).
// The kernel rescue console keeps the first keyboard and mouse of a virt
// board; the transport skips devices whose status is already set.
//
// Virtio 1.2 section 5.8. The event queue is polled when seat0 reads the
// device: Virtio input events already use the evdev type/code/value
// numbering of ok/uapi/input.h, so they pass through unchanged.

#include "../virtio/transport.hpp"

#include <ok/core/module_abi.hpp>
#include <ok/display/device.hpp>

namespace
{
using namespace ok;
namespace vio = os::drivers::virtio;

constexpr u32 virtio_input_device = 18;
constexpr u16 queue_size = 32;
constexpr usize max_devices = 2;
constexpr u8 config_select = 0, config_subsel = 1, config_size = 2;
constexpr u8 select_event_bits = 0x11;

struct Event
{
    u16 type, code;
    u32 value;
};
static_assert(sizeof(Event) == 8);

struct alignas(4096) Queue
{
    vio::Ring<queue_size> ring{};
    alignas(64) Event events[queue_size]{};
};
Queue queues[2]{}; // .bss, one per device.

class VirtioInput final : public display::InputDevice
{
  public:
    explicit VirtioInput(Queue &queue) : ring_(queue.ring), events_(queue.events) {}
    Status initialize(usize instance)
    {
        if (auto status = vio::discover(transport_, virtio_input_device, instance); !status) return status;
        claimed_ = true;
        if (auto status = vio::negotiate(transport_); !status) return fail(status);
        // Event types the device reports, read before DRIVER_OK (a configuration
        // write after it raises a configuration-change notification).
        for (u16 type = 0; type < 4; ++type)
        {
            transport_.config8(config_subsel, static_cast<u8>(type));
            transport_.config8(config_select, select_event_bits);
            if (transport_.config8(config_size)) capabilities_ |= 1u << type;
        }
        transport_.config8(config_select, 0);
        ring_.available.flags = vio::little(u16{1}); // Polled: no interrupts.
        for (u16 index = 0; index < queue_size; ++index)
        {
            ring_.descriptors[index] = {vio::little(vio::physical(&events_[index])), vio::little(u32{sizeof(Event)}),
                                        vio::little(vio::descriptor_write), 0};
            ring_.available.ring[index] = vio::little(index);
        }
        if (auto status = transport_.setup(0, queue_size, ring_.descriptors, &ring_.available, &ring_.used); !status)
            return fail(status);
        available_ = queue_size;
        vio::barrier();
        ring_.available.index = vio::little(available_);
        transport_.status(transport_.status() | vio::status_driver_ok);
        transport_.notify(0);
        ready_ = true;
        return Status::success();
    }
    u32 capabilities() const override { return capabilities_; }
    usize poll(std::span<display::InputRecord> out) override
    {
        if (!ready_) return 0;
        if (!interrupt_attempted_ && interrupt::platform_irqs_started()) attach_interrupt();
        usize count = 0;
        while (count < out.size())
        {
            vio::barrier();
            if (vio::little(*reinterpret_cast<volatile u16 *>(&ring_.used.index)) == used_) break;
            const auto element = ring_.used.ring[used_ % queue_size];
            ++used_;
            const auto id = static_cast<u16>(vio::little(element.id) % queue_size);
            const auto &event = events_[id];
            out[count++] = {vio::little(event.type), vio::little(event.code),
                            static_cast<i32>(vio::little(event.value))};
            ring_.available.ring[available_ % queue_size] = vio::little(id);
            vio::barrier();
            *reinterpret_cast<volatile u16 *>(&ring_.available.index) = vio::little(++available_);
        }
        if (count)
        {
            vio::barrier();
            transport_.notify(0);
            if (!interrupt_bound_) static_cast<void>(transport_.acknowledge()); // Bound: the handler reads it.
        }
        return count;
    }
    // Stops a device this instance claimed (an unclaimed transport has no registers).
    Status reset()
    {
        if (interrupt_bound_)
        {
            static_cast<void>(interrupt::unbind_platform_irq(line_.line, &VirtioInput::serve_interrupt, this));
            interrupt_bound_ = false;
        }
        ready_ = false;
        if (claimed_) transport_.status(0);
        claimed_ = false;
        return Status::success();
    }

  private:
    // Once the kernel's interrupt service runs, a used-buffer notification
    // raises the device's line: the interrupt ends the kernel's idle wait and
    // its next step drains the queue (seat0's service pass), so input reaches a
    // poll or blocked read without waiting for a tick. Without a line the
    // queue is drained on the tick.
    void attach_interrupt()
    {
        interrupt_attempted_ = true;
        auto line = transport_.interrupt_line();
        if (!line) return;
        if (!interrupt::bind_platform_irq(line.value().line, line.value().trigger, &VirtioInput::serve_interrupt, this))
            return;
        line_ = line.value();
        transport_.enable_interrupts();
        ring_.available.flags = 0;
        vio::barrier();
        interrupt_bound_ = true;
    }
    static void serve_interrupt(void *context, interrupt::IrqLine)
    {
        static_cast<void>(static_cast<VirtioInput *>(context)->transport_.acknowledge());
    }
    Status fail(Status status)
    {
        transport_.status(transport_.status() | vio::status_failed);
        return status;
    }
    vio::Transport transport_{};
    vio::Ring<queue_size> &ring_;
    Event *events_;
    u16 available_{0}, used_{0};
    u32 capabilities_{0};
    interrupt::PlatformLine line_{};
    bool interrupt_attempted_{false}, interrupt_bound_{false};
    bool claimed_{false};
    bool ready_{false};
};

VirtioInput devices[max_devices]{VirtioInput{queues[0]}, VirtioInput{queues[1]}};
constexpr std::string_view names[max_devices]{"virtio-input0", "virtio-input1"};
usize published = 0;

Status init(NativeModuleContext &context)
{
    for (usize index = 0; index < max_devices; ++index)
    {
        // Each instance takes the next unclaimed device: the ones taken before
        // it already have a status.
        auto status = devices[index].initialize(0);
        if (!status && status.code() == StatusCode::not_found && published) break;
        if (status)
            status = native_module_publish_device(context, ModuleDeviceClass::input, names[index],
                                                  display::input_interface,
                                                  static_cast<display::InputDevice *>(&devices[index]));
        if (!status)
        {
            // The loader withdraws what was published; stop every device
            // before its queue memory is released.
            for (usize started = 0; started <= index; ++started) static_cast<void>(devices[started].reset());
            return status;
        }
        ++published;
    }
    return Status::success();
}

Status exit(NativeModuleContext &context)
{
    for (usize index = published; index > 0; --index)
    {
        if (auto status = native_module_withdraw_device(context, names[index - 1]); !status) return status;
        static_cast<void>(devices[index - 1].reset());
    }
    published = 0;
    return Status::success();
}
} // namespace

OK_NATIVE_MODULE("virtio-input", "1", init, exit);
