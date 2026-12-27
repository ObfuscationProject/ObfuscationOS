// Native module "virtio-gpu": a 2D virtio-gpu scanout (the control queue
// only, polled). The framebuffer is module memory attached to the host
// resource as its backing; flush transfers the changed rectangle and flushes
// it. Only a mode switch needs two allocations. Published as "virtio-gpu0"
// with the kernel's scanout interface and attached to seat0 by the boot glue.
//
// Virtio 1.2 section 5.7. virtio-gpu has no vblank; the kernel's software
// vblank paces presents.

#include <ok/core/module_services.hpp>
#include <ok/display/device.hpp>
#include "../virtio/dma_queue.hpp"
#include "../virtio/transport.hpp"

namespace
{
using namespace ok;
namespace vio = os::drivers::virtio;

constexpr u32 virtio_gpu_device = 16;

// The modes the driver offers, in order of increasing area.
struct Mode
{
    u32 width, height;
};

constexpr Mode
    modes[]{{640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1280, 800}, {1366, 768}, {1600, 900}, {1920, 1080}};
constexpr usize mode_total = sizeof(modes) / sizeof(modes[0]);
constexpr usize default_mode = 2;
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
    response_error = 0x1200,
    response_error_invalid_parameter = 0x1205,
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

    bool operator==(const Rect&) const = default;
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

// File operations run outside the seat lock. Only the seat touches the queue.
class HostSize final : public ModuleFileOperations
{
public:
    std::atomic<u32> suggestion{};

    void release(ModuleFile&) override
    {
    }

    i64 read(ModuleFile&, const ModuleCall& call, uptr destination, usize size, u64& position) override
    {
        if (position)
        {
            return 0;
        }
        const u32 value = suggestion.load();
        if (size < sizeof(value))
        {
            return -22;
        }
        if (!native_module_copy_to_user(call, destination, &value, sizeof(value)))
        {
            return -14;
        }
        position += sizeof(value);
        return sizeof(value);
    }
};

HostSize host_size;
ModuleCharRegion* region{};

struct Resource
{
    u32 id{};
    u32* pixels{};
    u64 bus{};
    u32 bytes{};
    bool mapped{};
};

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
    Status initialize(NativeModuleContext context)
    {
        if (claimed_)
        {
            return Status::busy("virtio-gpu needs a confirmed reset");
        }
        if (auto status = memory_.allocate(context); !status)
        {
            return status;
        }
        context_ = context;
        if (auto status = vio::discover(transport_, virtio_gpu_device, 0); !status)
        {
            return status;
        }
        discovered_ = claimed_ = true;
        if (auto status = arch::initialize_clock(); !status)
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
        if (auto status = transport_.setup_dma(
                0,
                queue_size,
                memory_.address(memory_->control.descriptors),
                memory_.address(&memory_->control.available),
                memory_.address(&memory_->control.used)
            );
            !status)
        {
            return fail(status);
        }
        if (!vio::start_device(transport_))
        {
            return fail(Status::fault("Virtio device rejected DRIVER_OK"));
        }
        ready_ = true;
        if (!initial)
        {
            return replace(active_);
        }

        auto request = header(get_display_info);
        auto query = submit(&request, sizeof(request), sizeof(DisplayInfo), response_ok_display_info);
        if (!query && (used_ != available_ || !reply_))
        {
            return query;
        }
        const usize hint = query ? preferred_mode() : 0;
        const usize preferred = hint ? hint : default_mode;
        for (usize i = preferred + 1; i; --i)
        {
            // A shorter widescreen mode may be wider than the host.
            if (modes[i - 1].width > modes[preferred].width || modes[i - 1].height > modes[preferred].height)
            {
                continue;
            }
            if (auto status = replace(i - 1); status)
            {
                if (i - 1 != preferred)
                {
                    native_module_log(context_, "virtio-gpu: resources limited, using a smaller mode");
                }
                return status;
            }
            else if (i == 1 || spare_.pixels)
            {
                return status;
            }
        }
        return fail(Status::no_device("no usable virtio-gpu mode"));
    }

public:
    display::ScanoutMode mode() const override
    {
        return mode_at(active_);
    }

    usize mode_count() const override
    {
        if (stopped_ || (resetting_ && transport_.status()))
        {
            return 0;
        }
        if (!ready_ && retry_at_)
        {
            auto now = arch::monotonic_nanoseconds();
            if (!now || now.value() < retry_at_)
            {
                return 0;
            }
        }
        // GET_INFO provides an idle polling point even without presents.
        if (ready_ && pending_ == get_display_info && reclaim())
        {
            pending_ = 0;
            refresh_ = reply_ != response_ok_display_info;
            if (!refresh_)
            {
                host_size.suggestion.store(static_cast<u32>(preferred_mode()));
            }
            return mode_total;
        }
        if (!ready_ || pending_resource_ || pending_)
        {
            return mode_total;
        }
        const auto config = transport_.configuration();
        std::array<u32, 1> events{};
        if (refresh_ || (config.load(0, events) && (events[0] & 1u) && config.write32(4, 1)))
        {
            auto request = header(get_display_info);
            const auto before = available_;
            refresh_ = !submit(&request, sizeof(request), sizeof(DisplayInfo), response_ok_display_info);
            if (before != available_ && used_ != available_)
            {
                pending_ = get_display_info;
            }
            if (!refresh_)
            {
                host_size.suggestion.store(static_cast<u32>(preferred_mode()));
            }
        }
        return mode_total;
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

    Status set_mode(usize index) override
    {
        if (index >= mode_total)
        {
            return Status::invalid_argument("no such virtio-gpu mode");
        }
        if (index == active_)
        {
            return Status::success();
        }
        if (!ready_)
        {
            return Status::no_device("virtio-gpu is not ready");
        }
        return replace(index);
    }

    u32* framebuffer() override
    {
        return ready_ && !resetting_ ? current_.pixels : nullptr;
    }

    Status activate() override
    {
        if (stopped_ || !claimed_)
        {
            return Status::no_device("virtio-gpu offline");
        }
        if (!ready_ || transport_.status() != 15)
        {
            if (auto status = stop(); !status)
            {
                return status;
            }
            if (auto status = start(false); !status)
            {
                ready_ = false;
                auto now = arch::monotonic_nanoseconds();
                retry_at_ = now ? now.value() + 30'000'000'000ULL : 0;
                return status;
            }
            retry_at_ = 0;
        }
        if (auto status = scanout(current_.id, active_); !status)
        {
            return status;
        }
        showing_ = true;
        return Status::success();
    }

    Status deactivate() override
    {
        if (stopped_)
        {
            return {};
        }
        if (auto status = scanout(0, active_); !status)
        {
            return status;
        }
        showing_ = false;
        return Status::success();
    }

    Status flush(u32 x, u32 y, u32 w, u32 h) override
    {
        if (!ready_)
        {
            return Status::no_device("virtio-gpu is not ready");
        }
        // A late scanout may be displaying the rejected candidate.
        if (spare_.pixels)
        {
            if (auto status = retire(); !status && (restore_ || pending_resource_))
            {
                return status;
            }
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
        const Rect area{x, y, w, h};
        if (pending_ == set_scanout && !showing_ && target_ == current_.id && w == width && h == height && !stamp(area))
        {
            // The seat repeats its pre-activation blank before retrying activate.
            return Status::success();
        }
        if (pending_ == transfer_to_host_2d || pending_ == resource_flush)
        {
            if (!reclaim())
            {
                return Status::would_block("virtio-gpu frame pending");
            }
            const auto stage = pending_;
            pending_ = 0;
            if (reply_ == response_ok_nodata && area == area_)
            {
                const auto pixels = stamp(area);
                // Finish the transfer even during motion, unless a blank superseded it.
                if (stage == transfer_to_host_2d && (pixels || !stamp_))
                {
                    if (auto status = flush_resource(area, true); !status)
                    {
                        return status;
                    }
                }
                if (pixels == stamp_)
                {
                    return Status::success();
                }
            }
        }
        if (auto status = native_module_dma_sync_for_device(
                current_.bus + u64{y} * pitch + x * 4,
                (h - 1) * pitch + w * 4,
                DmaDirection::to_device
            );
            !status)
        {
            return status;
        }
        Transfer transfer{
            header(transfer_to_host_2d),
            rect(x, y, w, h),
            vio::little(u64{y} * pitch + u64{x} * 4),
            vio::little(current_.id),
            0
        };
        const auto before = available_;
        if (auto status = submit(&transfer, sizeof(transfer), sizeof(Header), response_ok_nodata); !status)
        {
            remember_frame(before, transfer_to_host_2d, area);
            return status;
        }
        return flush_resource(area);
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
        claimed_ = false;
        if (auto restored = os::drivers::pci::rollback_probe(transport_); !restored)
        {
            return restored.status();
        }
        discovered_ = false;
        return memory_.release();
    }

private:
    Status stop()
    {
        ready_ = false;
        if (!claimed_)
        {
            return {};
        }
        resetting_ = true;
        if (auto status = vio::reset_device(transport_); !status)
        {
            return status;
        }
        resetting_ = false;
        showing_ = restore_ = refresh_ = slow_ = false;
        pending_ = pending_resource_ = used_ = available_ = 0;
        memory_->control.available.index = memory_->control.used.index = 0;
        if (auto status = release(spare_); !status)
        {
            return status;
        }
        return release(current_);
    }

    // From the get_display_info response in memory_: the host's size of
    // scanout 0. GTK's initial 640x480 is not a size.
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
            return 0;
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

    // Only late commands need a pixel check. A blank must never match a user frame.
    u64 stamp(Rect area) const
    {
        u64 value = 0;
        u32 any = 0;
        for (u32 row = 0; row < area.height; ++row)
        {
            const auto* pixels = current_.pixels + (area.y + row) * modes[active_].width + area.x;
            for (u32 column = 0; column < area.width; ++column)
            {
                any |= pixels[column];
                value = value * 16777619 + pixels[column];
            }
        }
        return any && !value ? 1 : value;
    }

    void remember_frame(u16 before, u32 stage, Rect area)
    {
        if (before != available_ && used_ != available_)
        {
            pending_ = stage;
            area_ = area;
            stamp_ = stamp(area);
        }
    }

    Status flush_resource(Rect area, bool resumed = false)
    {
        Flush flush{header(resource_flush), rect(area.x, area.y, area.width, area.height), vio::little(current_.id), 0};
        const auto before = available_;
        auto result = submit(&flush, sizeof(flush), sizeof(Header), response_ok_nodata);
        if (resumed && before != available_ && used_ != available_)
        {
            // The flush belongs to the transfer's pixels, not the latest repaint.
            pending_ = resource_flush;
        }
        else
        {
            remember_frame(before, resource_flush, area);
        }
        return result;
    }

    Status release(Resource& resource)
    {
        if (resource.mapped)
        {
            if (auto status = native_module_dma_unmap(resource.bus, resource.bytes, DmaDirection::to_device); !status)
            {
                return status;
            }
            resource.mapped = false;
        }
        if (resource.pixels)
        {
            if (auto status = native_module_free(context_, resource.pixels, resource.bytes); !status)
            {
                return status;
            }
        }
        resource = {};
        return Status::success();
    }

    // Never recycle backing that the host might still own.
    Status retire()
    {
        // Do not create the same id twice or wait for a second unref.
        if (pending_resource_)
        {
            if (!reclaim())
            {
                return Status::would_block("virtio-gpu resource still pending");
            }
            const bool success = reply_ == response_ok_nodata;
            if ((pending_resource_ == resource_create_2d && reply_ && !success)
                || (pending_resource_ == resource_unref && success))
            {
                spare_.id = 0;
            }
            pending_resource_ = 0;
        }
        if (spare_.id)
        {
            if (restore_)
            {
                if (auto status = scanout(showing_ ? current_.id : 0, active_); !status)
                {
                    return status;
                }
                restore_ = false;
            }
            const auto before = available_;
            Unref unref{header(resource_unref), vio::little(spare_.id), 0};
            if (auto status = submit(&unref, sizeof(unref), sizeof(Header), response_ok_nodata); !status)
            {
                if (before != available_ && used_ != available_)
                {
                    pending_resource_ = resource_unref;
                }
                return status;
            }
            spare_.id = 0;
        }
        return release(spare_);
    }

    Status replace(usize index)
    {
        if (auto status = retire(); !status)
        {
            return status;
        }
        auto status = prepare(index);
        if (status && showing_)
        {
            status = scanout(spare_.id, index);
            restore_ = used_ != available_ || !reply_;
        }
        if (status)
        {
            const auto previous = current_;
            current_ = spare_;
            spare_ = previous;
            active_ = index;
        }
        // A refused unref after commit cannot undo the visible change.
        static_cast<void>(retire());
        return status;
    }

    Status prepare(usize index)
    {
        const auto mode = modes[index];
        const u32 id = current_.id == 1 ? 2 : 1;
        spare_.bytes = mode.width * mode.height * 4;
        auto pixels = native_module_allocate(context_, spare_.bytes);
        if (!pixels)
        {
            return pixels.status();
        }
        spare_.pixels = static_cast<u32*>(pixels.value());
        auto bus = native_module_dma_map(
            reinterpret_cast<uptr>(spare_.pixels),
            spare_.bytes,
            DmaDirection::to_device,
            native_module_dma_mask(64)
        );
        if (!bus)
        {
            return bus.status();
        }
        spare_.bus = bus.value();
        spare_.mapped = true;
        const auto before = available_;
        Create2d create{
            header(resource_create_2d),
            vio::little(id),
            vio::little(resource_format),
            vio::little(mode.width),
            vio::little(mode.height)
        };
        if (auto status = submit(&create, sizeof(create), sizeof(Header), response_ok_nodata); !status)
        {
            if (before != available_ && (used_ != available_ || !reply_))
            {
                // An invalid reply cannot rule out a successful create.
                spare_.id = id;
                if (used_ != available_)
                {
                    pending_resource_ = resource_create_2d;
                }
            }
            return status;
        }
        spare_.id = id;
        AttachBacking attach{
            header(resource_attach_backing),
            vio::little(id),
            vio::little(u32{1}),
            vio::little(spare_.bus),
            vio::little(mode.width * mode.height * 4),
            0
        };
        return submit(&attach, sizeof(attach), sizeof(Header), response_ok_nodata);
    }

    Status scanout(u32 resource, usize index)
    {
        if (!ready_)
        {
            return Status::no_device("virtio-gpu is not ready");
        }
        // A lease change can precede the next flush.
        if (pending_resource_)
        {
            if (auto status = retire(); !status && pending_resource_)
            {
                return status;
            }
        }
        const auto width = modes[index].width, height = modes[index].height;
        SetScanout command{
            header(set_scanout),
            resource ? rect(0, 0, width, height) : rect(0, 0, 0, 0),
            0,
            vio::little(resource)
        };
        if (pending_ == set_scanout && target_ == resource)
        {
            if (!reclaim())
            {
                return Status::would_block("virtio-gpu scanout pending");
            }
            pending_ = 0;
            if (reply_ == response_ok_nodata)
            {
                return Status::success();
            }
        }
        const auto before = available_;
        auto status = submit(&command, sizeof(command), sizeof(Header), response_ok_nodata);
        if (before != available_ && used_ != available_)
        {
            target_ = resource;
            pending_ = set_scanout;
        }
        return status;
    }

    // The device owns both buffers until it returns chain 0.
    bool reclaim() const
    {
        auto& used = memory_->control.used;
        if (vio::little(*reinterpret_cast<volatile u16*>(&used.index)) != available_)
        {
            return false;
        }
        vio::barrier();
        const auto element = used.ring[used_ % queue_size];
        if (vio::little(element.id) != 0)
        {
            return false;
        }
        reply_ = response_type(vio::little(element.length));
        ++used_;
        transport_.acknowledge();
        return true;
    }

    // One request/response pair on the control queue, polled to completion.
    Status submit(const void* request, usize request_bytes, usize response_bytes, u32 expected) const
    {
        if (request_bytes > memory_->request.size() || response_bytes > memory_->response.size())
        {
            return Status::invalid_argument("virtio-gpu command exceeds its staging buffer");
        }
        // A timeout or clock failure leaves the old command in flight.
        if (pending_resource_ || (used_ != available_ && !reclaim()))
        {
            return Status::would_block("virtio-gpu command still pending");
        }
        pending_ = 0;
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
            vio::little(memory_.address(memory_->request.data())),
            vio::little(static_cast<u32>(request_bytes)),
            vio::little(vio::descriptor_next),
            vio::little(u16{1})
        };
        ring.descriptors[1] = {
            vio::little(memory_.address(memory_->response.data())),
            vio::little(static_cast<u32>(response_bytes)),
            vio::little(vio::descriptor_write),
            0
        };
        ring.available.ring[available_ % queue_size] = 0;
        vio::barrier();
        *reinterpret_cast<volatile u16*>(&ring.available.index) = vio::little(++available_);
        vio::barrier();
        transport_.notify(0);
        const bool completed = slow_ ? reclaim() : wait();
        slow_ = !completed;
        if (!completed)
        {
            return Status::would_block("virtio-gpu command pending");
        }
        if (!reply_)
        {
            return Status::io_error("invalid virtio-gpu response");
        }
        if (reply_ != expected)
        {
            return Status::io_error("virtio-gpu refused a command");
        }
        return Status::success();
    }

    bool wait() const
    {
        auto clock = [] { return arch::monotonic_nanoseconds(); };
        auto started = clock();
        if (!started)
        {
            return reclaim();
        }
        auto status = os::drivers::detail::poll_until(
            {"virtio-gpu clock regressed", "virtio-gpu command timed out"},
            [&] { return reclaim(); },
            clock,
            started.value(),
            command_timeout_ns
        );
        return status.ok();
    }

    u32 response_type(u32 written) const
    {
        const auto expected = vio::little(memory_->control.descriptors[1].length);
        if (written != expected && written != sizeof(Header))
        {
            return 0;
        }
        Header answer{};
        auto* target = reinterpret_cast<std::byte*>(&answer);
        for (usize index = 0; index < sizeof(answer); ++index)
        {
            target[index] = memory_->response[index];
        }
        // A refused display query returns just the error header.
        const auto type = vio::little(answer.type);
        if (type >= response_error && type <= response_error_invalid_parameter)
        {
            return written == sizeof(Header) ? type : 0;
        }
        const auto success = expected == sizeof(Header) ? response_ok_nodata : response_ok_display_info;
        return written == expected && type == success ? type : 0;
    }

    Status fail(Status status)
    {
        ready_ = false;
        transport_.status(transport_.status() | vio::status_failed);
        return status;
    }

    mutable bool refresh_{}, slow_{};
    mutable u32 pending_{}, reply_{};
    u32 target_{};
    Rect area_{};
    u64 stamp_{};
    mutable vio::Transport transport_{};
    mutable u16 available_{0}, used_{0};
    NativeModuleContext context_{};
    Resource current_{}, spare_{};
    bool restore_{};
    u32 pending_resource_{};
    usize active_{0};
    bool stopped_{}, resetting_{}, discovered_{};
    u64 retry_at_{};
    bool claimed_{false}, ready_{false}, showing_{false};
};

VirtioGpu gpu;
constexpr std::string_view device_name{"virtio-gpu0"};

Status start(NativeModuleContext& context)
{
    if (auto status = gpu.initialize(context); !status)
    {
        return status;
    }
    auto node = native_module_register_chrdev(context, 0, 0, 1, "virtio-gpu-size", host_size, nullptr);
    if (node)
    {
        region = node.value();
        if (!native_module_chrdev_add_node(context, region, 0, "virtio-gpu-size", 0444))
        {
            static_cast<void>(native_module_unregister_chrdev(context, region));
            region = nullptr;
        }
    }
    auto published = native_module_publish_device(
        context,
        ModuleDeviceClass::display,
        device_name,
        display::scanout_interface,
        static_cast<display::ScanoutDevice*>(&gpu)
    );
    if (!published && region)
    {
        static_cast<void>(native_module_unregister_chrdev(context, region));
    }
    return published;
}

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
    auto status = start(context);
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
    if (auto status = gpu.reset(); !status)
    {
        return status;
    }
    if (auto status = native_module_withdraw_device(context, device_name); !status)
    {
        return status;
    }
    if (region)
    {
        if (auto status = native_module_unregister_chrdev(context, region); !status)
        {
            return status;
        }
    }
    return Status::success();
}
} // namespace

OK_NATIVE_MODULE("virtio-gpu", "1", init, exit);
