// Native module "virtio-gpu": a 2D virtio-gpu scanout (the control queue
// only, polled). The framebuffer is module memory attached to the host
// resource as its backing; flush transfers the changed rectangle and flushes
// it. Modes 640x480, 800x600 and 1024x768 switch by creating a resource of
// the new size over the same memory; it starts in the largest mode the host's
// display has room for (QEMU: xres= and yres=). It is published as "virtio-gpu0" with the kernel's scanout interface
// (ok/display/device.hpp) and attached to seat0 by the boot glue.
//
// Virtio 1.2 section 5.7. virtio-gpu has no vblank; the kernel's software
// vblank paces presents.

#include <ok/core/module_abi.hpp>
#include <ok/display/device.hpp>
#include "../virtio/dma_queue.hpp"
#include "../virtio/transport.hpp"

namespace
{
using namespace ok;
namespace vio = os::drivers::virtio;

constexpr u32 virtio_gpu_device = 16;

// The modes the driver offers; the framebuffer is sized for the largest.
struct Mode
{
    u32 width, height;
};

constexpr Mode modes[]{{640, 480}, {800, 600}, {1024, 768}};
constexpr usize mode_total = sizeof(modes) / sizeof(modes[0]);
constexpr u32 max_width = 1024, max_height = 768;
constexpr u64 command_timeout_ns = 2'000'000'000;
constexpr u16 queue_size = 8;

enum : u32
{
    get_display_info = 0x0100,
    resource_create_2d = 0x0101,
    resource_unref = 0x0102,
    set_scanout = 0x0103,
    resource_flush = 0x0104,
    transfer_to_host_2d = 0x0105,
    resource_attach_backing = 0x0106,
    response_ok_nodata = 0x1100,
    response_ok_display_info = 0x1101,
};

// The resource format whose memory order matches a native-endian 0x00RRGGBB word.
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
constexpr u32 resource_format = 4; // X8R8G8B8_UNORM: bytes X, R, G, B
#else
constexpr u32 resource_format = 2; // B8G8R8X8_UNORM: bytes B, G, R, X
#endif

struct Header
{
    u32 type, flags;
    u64 fence;
    u32 context;
    u8 ring, padding[3];
};

static_assert(sizeof(Header) == 24);

struct Rect
{
    u32 x, y, width, height;
};

struct DisplayInfo
{
    Header header;

    struct
    {
        Rect rect;
        u32 enabled, flags;
    } modes[16];
};

static_assert(sizeof(DisplayInfo) == 408);

struct Create2d
{
    Header header;
    u32 resource, format, width, height;
};

struct Unref
{
    Header header;
    u32 resource, padding;
};

struct AttachBacking
{
    Header header;
    u32 resource, entries;
    u64 address;
    u32 length, padding;
};

static_assert(sizeof(AttachBacking) == 48);

struct SetScanout
{
    Header header;
    Rect rect;
    u32 scanout, resource;
};

struct Flush
{
    Header header;
    Rect rect;
    u32 resource, padding;
};

struct Transfer
{
    Header header;
    Rect rect;
    u64 offset;
    u32 resource, padding;
};

static_assert(sizeof(Transfer) == 56);

struct alignas(4096) Memory
{
    vio::Ring<queue_size> control{};
    alignas(64) std::array<std::byte, 512> request{};
    alignas(64) std::array<std::byte, 512> response{};
};

vio::DmaQueue<Memory> memory_{};
alignas(4096) u32 framebuffer_[max_width * max_height]{};

Header header(u32 type)
{
    return {vio::little(type), 0, 0, 0, 0, {}};
}

Rect rect(u32 x, u32 y, u32 w, u32 h)
{
    return {vio::little(x), vio::little(y), vio::little(w), vio::little(h)};
}

class VirtioGpu final : public display::ScanoutDevice
{
public:
    Status initialize(const NativeModuleContext& context)
    {
        if (claimed_)
        {
            return Status::busy("virtio-gpu needs a confirmed reset");
        }
        if (!discovered_)
        {
            if (auto status = vio::discover(transport_, virtio_gpu_device, 0); !status)
            {
                return status;
            }
            discovered_ = true;
        }
        claimed_ = true;
        if (auto status = arch::initialize_clock(); !status)
        {
            return status;
        }
        if (auto status = vio::reset(transport_); !status)
        {
            return status;
        }
        if (auto status = memory_.allocate(context); !status)
        {
            return status;
        }
        return start(true);
    }

private:
    Status start(bool initial)
    {
        if (auto status = vio::negotiate(transport_); !status)
        {
            return fail(status);
        }
        memory_->control.available.flags = vio::little(u16{1}); // Polled: no interrupts.
        if (auto status = transport_.setup(
                0,
                queue_size,
                memory_->control.descriptors,
                &memory_->control.available,
                &memory_->control.used
            );
            !status)
        {
            return fail(status);
        }
        os::drivers::pci::commit_probe(transport_);
        transport_.status(transport_.status() | vio::status_driver_ok);
        ready_ = true;

        if (initial)
        {
            auto request = header(get_display_info);
            if (auto status = submit(&request, sizeof(request), sizeof(DisplayInfo), response_ok_display_info); !status)
            {
                return status;
            }
            active_ = preferred_mode();
        }
        return provision();
    }

    Status provision()
    {
        if (auto status = create_resource(1, modes[active_]); !status)
        {
            spare_ = 1;
            return status;
        }
        resource_ = 1;
        return Status::success();
    }

    Status recover()
    {
        if (stopped_)
        {
            return Status::no_device("virtio-gpu shut down");
        }
        if (ready_)
        {
            if (auto status = settle(); !status)
            {
                return status;
            }
            return resource_ ? Status::success() : provision();
        }
        if (!claimed_ || !memory_)
        {
            return Status::no_device("virtio-gpu is detached");
        }
        if (auto status = stop(); !status)
        {
            return status;
        }
        rebuilding_ = true;
        return start(false);
    }

public:
    display::ScanoutMode mode() const override
    {
        return mode_at(active_);
    }

    usize mode_count() const override
    {
        // Give other scanouts a turn after a failed rebuild.
        if (!ready_ && rebuilding_)
        {
            auto now = arch::monotonic_nanoseconds();
            if (!now || now.value() < retry_at_)
            {
                return 0;
            }
        }
        return resetting_ && transport_.status() ? 0 : mode_total;
    }

    display::ScanoutMode mode_at(usize index) const override
    {
        if (index >= mode_total)
        {
            return {};
        }
        return {modes[index].width, modes[index].height, modes[index].width * 4, 60000, false};
    }

    usize active_mode() const override
    {
        return active_;
    }

    // A new host resource of the new size over the same backing memory; the
    // scanout moves to it when it is showing, then the old one is released.
    Status set_mode(usize index) override
    {
        if (index >= mode_total)
        {
            return Status::invalid_argument("no such virtio-gpu mode");
        }
        if (auto status = settle(); !status)
        {
            return status;
        }
        if (!resource_)
        {
            return Status::would_block("virtio-gpu rebuilding");
        }
        if (index == active_)
        {
            return Status::success();
        }
        const u32 next = resource_ == 1 ? 2 : 1;
        if (auto status = create_resource(next, modes[index]); !status)
        {
            spare_ = next;
            return status;
        }
        const auto previous = resource_;
        const auto old_mode = active_;
        resource_ = next;
        active_ = index;
        if (showing_)
        {
            if (auto status = scanout(resource_); !status)
            {
                spare_ = next;
                restore_ = true;
                resource_ = previous;
                active_ = old_mode;
                return status;
            }
        }
        // The new scanout is committed even if freeing the old id takes longer.
        auto status = unref(previous);
        return ready_ ? Status::success() : status;
    }

    u32* framebuffer() override
    {
        return ready_ && resource_ ? framebuffer_ : nullptr;
    }

    Status activate() override
    {
        if (auto status = recover(); !status)
        {
            return status;
        }
        // The next operation waits for this selection even after a timeout.
        showing_ = true;
        return scanout(resource_);
    }

    Status deactivate() override
    {
        if (stopped_)
        {
            return Status::success();
        }
        if (auto status = settle(); !status)
        {
            return status;
        }
        showing_ = false;
        return scanout(0);
    }

    Status flush(u32 x, u32 y, u32 w, u32 h) override
    {
        if (auto status = settle(); !status)
        {
            return status;
        }
        if (!resource_)
        {
            return Status::would_block("virtio-gpu rebuilding");
        }
        const auto width = modes[active_].width, height = modes[active_].height, pitch = width * 4;
        if (x >= width || y >= height || !w || !h)
        {
            return Status::success();
        }
        if (w > width - x)
        {
            w = width - x;
        }
        if (h > height - y)
        {
            h = height - y;
        }
        Transfer transfer{
            header(transfer_to_host_2d),
            rect(x, y, w, h),
            vio::little(u64{y} * pitch + u64{x} * 4),
            vio::little(resource_),
            0
        };
        if (auto status = submit(&transfer, sizeof(transfer), sizeof(Header), response_ok_nodata); !status)
        {
            return status;
        }
        Flush flush{header(resource_flush), rect(x, y, w, h), vio::little(resource_), 0};
        auto status = submit(&flush, sizeof(flush), sizeof(Header), response_ok_nodata);
        if (status)
        {
            rebuilding_ = false;
        }
        return status;
    }

    Status shutdown(ModuleShutdownPhase phase)
    {
        if (stopped_ || !claimed_ || !ready_ || resetting_ || !memory_ || transport_.status() != 15)
        {
            return Status::unsupported("virtio-gpu shutdown owner is not ready");
        }
        switch (phase)
        {
            case ModuleShutdownPhase::capability:
            case ModuleShutdownPhase::preflight:
                return {};
            case ModuleShutdownPhase::stop:
                stopped_ = true;
                return stop();
        }
        return Status::unsupported();
    }

    Status reset()
    {
        if (auto status = stop(); !status)
        {
            return status;
        }
        rebuilding_ = false;
        claimed_ = false;
        if (os::drivers::pci::rollback_probe(transport_))
        {
            discovered_ = false;
        }
        return memory_.release();
    }

private:
    Status stop()
    {
        ready_ = false;
        if (!claimed_)
        {
            return Status::success();
        }
        resetting_ = true;
        if (auto status = vio::reset(transport_); !status)
        {
            return status;
        }
        resetting_ = false;
        if (memory_)
        {
            memory_->control.available.index = memory_->control.used.index = 0;
        }
        used_ = available_ = 0;
        resource_ = spare_ = 0;
        showing_ = restore_ = false;
        return Status::success();
    }

    // From the get_display_info response in memory_: the host's size of
    // scanout 0. The smallest mode without one, or when nothing fits.
    usize preferred_mode() const
    {
        DisplayInfo info{};
        auto* target = reinterpret_cast<std::byte*>(&info);
        for (usize index = 0; index < sizeof(info); ++index)
        {
            target[index] = memory_->response[index];
        }
        const auto& host = info.modes[0];
        usize best = 0;
        if (!vio::little(host.enabled))
        {
            return best;
        }
        for (usize index = 1; index < mode_total; ++index)
        {
            if (modes[index].width <= vio::little(host.rect.width)
                && modes[index].height <= vio::little(host.rect.height))
            {
                best = index;
            }
        }
        return best;
    }

    Status unref(u32 id)
    {
        Unref command{header(resource_unref), vio::little(id), 0};
        return submit(&command, sizeof(command), sizeof(Header), response_ok_nodata);
    }

    // An abandoned mode switch may still own a resource or change the scanout.
    Status settle()
    {
        if (!ready_)
        {
            return Status::no_device("virtio-gpu is not ready");
        }
        if (used_ != available_)
        {
            if (auto status = reclaim(response_ok_nodata); !status)
            {
                return status;
            }
        }
        if (restore_)
        {
            restore_ = false;
            if (auto status = scanout(resource_); !status)
            {
                return status;
            }
        }
        if (spare_)
        {
            const auto id = spare_;
            spare_ = 0;
            return unref(id);
        }
        return Status::success();
    }

    Status create_resource(u32 id, Mode mode)
    {
        Create2d create{
            header(resource_create_2d),
            vio::little(id),
            vio::little(resource_format),
            vio::little(mode.width),
            vio::little(mode.height)
        };
        if (auto status = submit(&create, sizeof(create), sizeof(Header), response_ok_nodata); !status)
        {
            return status;
        }
        AttachBacking attach{
            header(resource_attach_backing),
            vio::little(id),
            vio::little(u32{1}),
            vio::little(vio::physical(framebuffer_)),
            vio::little(mode.width * mode.height * 4),
            0
        };
        return submit(&attach, sizeof(attach), sizeof(Header), response_ok_nodata);
    }

    Status scanout(u32 resource)
    {
        if (!ready_)
        {
            return Status::no_device("virtio-gpu is not ready");
        }
        const auto width = modes[active_].width, height = modes[active_].height;
        SetScanout command{
            header(set_scanout),
            resource ? rect(0, 0, width, height) : rect(0, 0, 0, 0),
            0,
            vio::little(resource)
        };
        return submit(&command, sizeof(command), sizeof(Header), response_ok_nodata);
    }

    // The device owns both buffers until it returns chain 0.
    Status reclaim(u32 expected)
    {
        auto& used = memory_->control.used;
        const auto index = vio::little(*reinterpret_cast<volatile u16*>(&used.index));
        if (index == used_)
        {
            return Status::would_block("virtio-gpu command still pending");
        }
        vio::barrier();
        if (index != available_ || vio::little(used.ring[used_ % queue_size].id) != 0)
        {
            return fail(Status::io_error("invalid virtio-gpu completion"));
        }
        ++used_;
        transport_.acknowledge();
        Header answer{};
        auto* target = reinterpret_cast<std::byte*>(&answer);
        for (usize index = 0; index < sizeof(answer); ++index)
        {
            target[index] = memory_->response[index];
        }
        if (vio::little(answer.type) != expected)
        {
            return fail(Status::io_error("virtio-gpu refused a command"));
        }
        return Status::success();
    }

    // One request/response pair on the control queue, polled to completion.
    Status submit(const void* request, usize request_bytes, usize response_bytes, u32 expected)
    {
        if (!ready_)
        {
            return Status::no_device("virtio-gpu is not ready");
        }
        if (request_bytes > memory_->request.size() || response_bytes > memory_->response.size())
        {
            return Status::invalid_argument("virtio-gpu command exceeds its staging buffer");
        }
        const auto* source = static_cast<const std::byte*>(request);
        for (usize index = 0; index < request_bytes; ++index)
        {
            memory_->request[index] = source[index];
        }
        for (auto& byte : memory_->response)
        {
            byte = std::byte{};
        }
        auto& ring = memory_->control;
        ring.descriptors[0] = {
            vio::little(vio::physical(memory_->request.data())),
            vio::little(static_cast<u32>(request_bytes)),
            vio::little(vio::descriptor_next),
            vio::little(u16{1})
        };
        ring.descriptors[1] = {
            vio::little(vio::physical(memory_->response.data())),
            vio::little(static_cast<u32>(response_bytes)),
            vio::little(vio::descriptor_write),
            0
        };
        ring.available.ring[available_ % queue_size] = 0;
        vio::barrier();
        *reinterpret_cast<volatile u16*>(&ring.available.index) = vio::little(++available_);
        vio::barrier();
        transport_.notify(0);
        auto started = arch::monotonic_nanoseconds();
        if (!started)
        {
            return started.status();
        }
        os::drivers::detail::PollLimit limit{started.value()};
        for (auto status = reclaim(expected); !status; status = reclaim(expected))
        {
            if (status.code() != StatusCode::would_block)
            {
                return status;
            }
            auto now = arch::monotonic_nanoseconds();
            if (!now)
            {
                return now.status();
            }
            if (limit.expired(now.value()) || now.value() - started.value() > command_timeout_ns)
            {
                return status;
            }
        }
        return Status::success();
    }

    Status fail(Status status)
    {
        ready_ = false;
        if (rebuilding_)
        {
            auto now = arch::monotonic_nanoseconds();
            retry_at_ = now ? now.value() + 30'000'000'000ULL : 0;
        }
        transport_.status(transport_.status() | vio::status_failed);
        return status;
    }

    bool stopped_{};
    bool rebuilding_{};
    u64 retry_at_{};
    vio::Transport transport_{};
    u16 available_{0}, used_{0};
    u32 resource_{0}, spare_{0};
    bool restore_{};
    usize active_{0};
    bool discovered_{false}, claimed_{false}, resetting_{false}, ready_{false}, showing_{false};
};

VirtioGpu gpu;
constexpr std::string_view device_name{"virtio-gpu0"};

Status shutdown(ModuleShutdownPhase phase)
{
    return gpu.shutdown(phase);
}

Status init(NativeModuleContext& context)
{
    if (auto status = native_module_register_shutdown(context, shutdown); !status)
    {
        return status;
    }
    auto status = gpu.initialize(context);
    if (status)
    {
        status = native_module_publish_device(
            context,
            ModuleDeviceClass::display,
            device_name,
            display::scanout_interface,
            static_cast<display::ScanoutDevice*>(&gpu)
        );
    }
    if (!status)
    {
        if (auto reset = gpu.reset(); !reset)
        {
            return reset;
        }
    }
    return status;
}

Status exit(NativeModuleContext& context)
{
    if (auto status = native_module_withdraw_device(context, device_name); !status)
    {
        return status;
    }
    return gpu.reset();
}
} // namespace

OK_NATIVE_MODULE("virtio-gpu", "1", init, exit);
