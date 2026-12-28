// Native module "virtio-gpu": a 2D virtio-gpu scanout (the control queue
// only, polled). The seat may redraw before a timed-out transfer returns,
// so only the driver writes the attached backing. Published as "virtio-gpu0"
// with the kernel's scanout interface and attached to seat0 by the boot glue.
// A device that answers wrongly is reset and set up again by the next lease;
// while that fails it offers no modes, so another scanout gets its turn.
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
constexpr u64 mode_timeout_ns = 250'000'000;
constexpr u64 poll_ns = 100'000'000;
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
    response_out_of_memory = 0x1201,
    response_invalid_resource = 0x1203,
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
    u32* backing{};
    bool uncertain{};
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
    Status initialize(const NativeModuleContext& context)
    {
        if (claimed_)
        {
            return Status::busy("virtio-gpu needs a confirmed reset");
        }
        context_ = context;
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
        if (auto status = memory_.allocate(context); !status)
        {
            return status;
        }
        if (auto status = start(); !status)
        {
            return status;
        }
        auto request = header(get_display_info);
        auto query = submit(&request, sizeof(request), sizeof(DisplayInfo), response_ok_display_info);
        if (!query && (used_ != available_ || !reply_))
        {
            return query;
        }
        const usize hint = query ? preferred_mode() : 0;
        host_size.suggestion.store(static_cast<u32>(hint));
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

private:
    Status start()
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
        if (!vio::start_device(transport_))
        {
            return fail(Status::fault("Virtio device rejected DRIVER_OK"));
        }
        os::drivers::pci::commit_probe(transport_);
        ready_ = true;
        return Status::success();
    }

    // Without a queue or a picture: start again with fresh host resources.
    Status recover()
    {
        if (stopped_)
        {
            return Status::no_device("virtio-gpu shut down");
        }
        if (ready_ && !broken_ && current_.pixels)
        {
            return Status::success();
        }
        if (!claimed_ || !memory_)
        {
            return Status::no_device("virtio-gpu is detached");
        }
        if (!ready_ || broken_)
        {
            if (auto status = quiesce(); !status)
            {
                return status;
            }
            if (auto status = release_all(); !status)
            {
                return status;
            }
            rebuilding_ = true;
            if (auto status = start(); !status)
            {
                return give_up(status);
            }
        }
        // A slow device finishes the picture in a later activation.
        auto status = replace(active_);
        return status || (status.code() == StatusCode::would_block && !broken_) ? status : give_up(status);
    }

    Status give_up(Status status)
    {
        ready_ = false;
        auto now = arch::monotonic_nanoseconds();
        retry_at_ = now ? now.value() + 30'000'000'000ULL : 0;
        return status;
    }

public:
    display::ScanoutMode mode() const override
    {
        return mode_at(active_);
    }

    usize mode_count() const override
    {
        if (!ready_)
        {
            // Give other scanouts a turn after a failed rebuild.
            auto now = arch::monotonic_nanoseconds();
            const bool waiting = rebuilding_ && (!now || now.value() < retry_at_);
            return waiting || (resetting_ && transport_.status()) ? 0 : mode_total;
        }
        // GET_INFO provides an idle polling point even without presents.
        if (pending_ == get_display_info && reclaim())
        {
            pending_ = 0;
            refresh_ = reply_ != response_ok_display_info;
            if (!refresh_)
            {
                host_size.suggestion.store(static_cast<u32>(preferred_mode()));
            }
            return mode_total;
        }
        if (broken_ || pending_resource_ || pending_)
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
        if (!ready_)
        {
            return Status::no_device("virtio-gpu is not ready");
        }
        if (!current_.pixels)
        {
            return Status::would_block("virtio-gpu rebuilding");
        }
        if (index == active_)
        {
            return restore_ ? retire() : Status::success();
        }
        auto start = arch::monotonic_nanoseconds();
        switching_ = true;
        started_ = start ? start.value() : 0;
        auto result = replace(index);
        switching_ = false;
        return result;
    }

    u32* framebuffer() override
    {
        return ready_ && !broken_ ? current_.pixels : nullptr;
    }

    Status activate() override
    {
        if (auto status = recover(); !status)
        {
            return status;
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
            return Status::success();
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
        if (!current_.pixels)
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
        // Activation retries repeat the blank. Only skip an already delivered image.
        if (!dirty_.width && pending_ == set_scanout && !showing_ && target_ == current_.id && w == width && h == height
            && matches({x, y, w, h}))
        {
            return Status::success();
        }
        // Preserve damage even if the next retry names a different rectangle.
        if (dirty_.width)
        {
            const auto right = x + w > dirty_.x + dirty_.width ? x + w : dirty_.x + dirty_.width;
            const auto bottom = y + h > dirty_.y + dirty_.height ? y + h : dirty_.y + dirty_.height;
            x = x < dirty_.x ? x : dirty_.x;
            y = y < dirty_.y ? y : dirty_.y;
            w = right - x;
            h = bottom - y;
        }
        dirty_ = {x, y, w, h};
        auto result = present(dirty_, width, pitch);
        if (result)
        {
            dirty_ = {};
            rebuilding_ = false;
        }
        return result;
    }

    Status present(Rect area, u32 width, u32 pitch)
    {
        if (spare_.pixels || spare_.backing)
        {
            if (auto status = retire(); !status && (restore_ || pending_resource_))
            {
                return status;
            }
        }
        auto [x, y, w, h] = area;
        if (pending_ == transfer_to_host_2d || pending_ == resource_flush)
        {
            if (!reclaim())
            {
                return Status::would_block("virtio-gpu frame pending");
            }
            const auto stage = pending_;
            pending_ = 0;
            if (reply_ == response_ok_nodata && area == area_ && matches(area))
            {
                return stage == transfer_to_host_2d ? flush_resource(area) : Status::success();
            }
        }
        for (u32 row = y; row < y + h; ++row)
        {
            const auto offset = row * width + x;
            for (u32 i = 0; i < w; ++i)
            {
                current_.backing[offset + i] = current_.pixels[offset + i];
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
        if (stopped_ || !claimed_ || !ready_ || broken_ || resetting_ || !memory_ || transport_.status() != 15)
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
                return quiesce();
        }
        return Status::unsupported();
    }

    Status reset()
    {
        if (auto status = quiesce(); !status)
        {
            return status;
        }
        rebuilding_ = false;
        claimed_ = false;
        if (os::drivers::pci::rollback_probe(transport_))
        {
            discovered_ = false;
        }
        if (auto status = release_all(); !status)
        {
            return status;
        }
        return memory_.release();
    }

private:
    // Confirmed, the reset ends every command and host resource.
    Status quiesce()
    {
        ready_ = false;
        if (!claimed_)
        {
            return Status::success();
        }
        resetting_ = true;
        if (auto status = vio::reset_device(transport_); !status)
        {
            return status;
        }
        resetting_ = false;
        if (memory_)
        {
            memory_->control.available.index = memory_->control.used.index = 0;
        }
        used_ = available_ = 0;
        pending_ = pending_resource_ = reply_ = 0;
        broken_ = refresh_ = restore_ = showing_ = false;
        dirty_ = {};
        return Status::success();
    }

    Status release_all()
    {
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

    bool matches(Rect area) const
    {
        for (u32 row = 0; row < area.height; ++row)
        {
            const auto offset = (area.y + row) * modes[active_].width + area.x;
            for (u32 column = 0; column < area.width; ++column)
            {
                const auto pixel = current_.pixels[offset + column];
                if (pixel != current_.backing[offset + column])
                {
                    return false;
                }
            }
        }
        return true;
    }

    void remember_frame(u16 before, u32 stage, Rect area)
    {
        if (before != available_ && used_ != available_)
        {
            pending_ = stage;
            area_ = area;
        }
    }

    Status flush_resource(Rect area)
    {
        Flush flush{header(resource_flush), rect(area.x, area.y, area.width, area.height), vio::little(current_.id), 0};
        const auto before = available_;
        auto result = submit(&flush, sizeof(flush), sizeof(Header), response_ok_nodata);
        remember_frame(before, resource_flush, area);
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
        if (resource.backing)
        {
            if (auto status = native_module_free(context_, resource.backing, resource.bytes); !status)
            {
                return status;
            }
            resource.backing = nullptr;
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
            if (!reply_)
            {
                spare_.uncertain = true;
            }
            const bool success =
                reply_ == response_ok_nodata || (spare_.uncertain && reply_ == response_invalid_resource);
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
                if (before == available_ || pending_resource_ || !spare_.uncertain
                    || reply_ != response_invalid_resource)
                {
                    if (before != available_ && used_ == available_ && !reply_)
                    {
                        spare_.uncertain = true;
                    }
                    return status;
                }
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
            dirty_ = {};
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
        auto backing = native_module_allocate(context_, spare_.bytes);
        if (!backing)
        {
            return backing.status();
        }
        spare_.backing = static_cast<u32*>(backing.value());
        auto bus = native_module_dma_map(
            reinterpret_cast<uptr>(spare_.backing),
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
                spare_.uncertain = used_ == available_;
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

    u16 returned() const
    {
        return vio::little(*reinterpret_cast<volatile u16*>(&memory_->control.used.index));
    }

    bool reclaim() const
    {
        const auto count = returned();
        if (broken_ || count == used_)
        {
            return false;
        }
        vio::barrier();
        const auto element = memory_->control.used.ring[used_ % queue_size];
        const auto length = vio::little(element.length);
        Header answer{};
        auto* target = reinterpret_cast<std::byte*>(&answer);
        for (usize index = 0; index < sizeof(answer); ++index)
        {
            target[index] = memory_->response[index];
        }

        // Only a matching fence returns ownership. The result can still be malformed.
        if (count != available_ || vio::little(element.id) != head_ || length < 16 || vio::little(answer.flags) != 1
            || vio::little(answer.fence) != fence_)
        {
            broken_ = true;
            return false;
        }
        reply_ = response_type(length, vio::little(answer.type));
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
        if (broken_ || returned() != used_)
        {
            broken_ = true;
            return Status::io_error("unexpected virtio-gpu completion");
        }
        pending_ = 0;
        const auto* source = static_cast<const std::byte*>(request);
        for (usize index = 0; index < request_bytes; ++index)
        {
            memory_->request[index] = source[index];
        }
        Header fenced{};
        __builtin_memcpy(&fenced, source, sizeof(fenced));
        fenced.flags = vio::little(u32{1});
        fenced.fence = vio::little(++fence_);
        __builtin_memcpy(memory_->request.data(), &fenced, sizeof(fenced));
        for (auto& byte : memory_->response)
        {
            byte = std::byte{};
        }
        auto& ring = memory_->control;
        head_ = 2 * (available_ % (queue_size / 2));
        ring.descriptors[head_] = {
            vio::little(vio::physical(memory_->request.data())),
            vio::little(static_cast<u32>(request_bytes)),
            vio::little(vio::descriptor_next),
            vio::little(static_cast<u16>(head_ + 1))
        };
        ring.descriptors[head_ + 1] = {
            vio::little(vio::physical(memory_->response.data())),
            vio::little(static_cast<u32>(response_bytes)),
            vio::little(vio::descriptor_write),
            0
        };
        ring.available.ring[available_ % queue_size] = vio::little(head_);
        vio::barrier();
        *reinterpret_cast<volatile u16*>(&ring.available.index) = vio::little(++available_);
        vio::barrier();
        transport_.notify(0);
        if (!wait())
        {
            return Status::would_block("virtio-gpu command pending");
        }
        if (reply_ != expected)
        {
            const auto type = vio::little(fenced.type);
            if ((type == transfer_to_host_2d || type == resource_flush)
                && (!reply_ || reply_ == response_error || reply_ == response_out_of_memory))
            {
                return Status::would_block("virtio-gpu frame needs retransmission");
            }
            return Status::io_error(reply_ ? "virtio-gpu refused a command" : "invalid virtio-gpu response");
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
            [&] { return reclaim() || broken_; },
            clock,
            switching_ ? started_ : started.value(),
            switching_        ? mode_timeout_ns
            : current_.pixels ? poll_ns
                              : command_timeout_ns
        );
        return status.ok() && !broken_;
    }

    u32 response_type(u32 written, u32 type) const
    {
        const auto expected = vio::little(memory_->control.descriptors[head_ + 1].length);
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

    mutable bool refresh_{}, broken_{};
    mutable u64 fence_{};
    mutable u16 head_{};
    bool switching_{};
    u64 started_{};
    mutable u32 pending_{}, reply_{};
    u32 target_{};
    Rect area_{};
    Rect dirty_{};
    mutable vio::Transport transport_{};
    mutable u16 available_{0}, used_{0};
    NativeModuleContext context_{};
    Resource current_{}, spare_{};
    bool restore_{};
    u32 pending_resource_{};
    usize active_{0};
    u64 retry_at_{};
    bool discovered_{false}, claimed_{false}, resetting_{false}, ready_{false}, showing_{false};
    bool rebuilding_{false}, stopped_{false};
};

VirtioGpu gpu;
constexpr std::string_view device_name{"virtio-gpu0"};

Status shutdown(ModuleShutdownPhase phase)
{
    return gpu.shutdown(phase);
}

// The compositor reads the host's suggested size here. A file still open
// keeps the module.
Status remove_node(NativeModuleContext& context)
{
    if (region)
    {
        if (auto status = native_module_unregister_chrdev(context, region); !status)
        {
            return status;
        }
        region = nullptr;
    }
    return Status::success();
}

Status start(NativeModuleContext& context)
{
    if (auto status = gpu.initialize(context); !status)
    {
        return status;
    }
    if (auto node = native_module_register_chrdev(context, 0, 0, 1, "virtio-gpu-size", host_size, nullptr))
    {
        region = node.value();
        if (!native_module_chrdev_add_node(context, region, 0, "virtio-gpu-size", 0444))
        {
            static_cast<void>(remove_node(context));
        }
    }
    return native_module_publish_device(
        context,
        ModuleDeviceClass::display,
        device_name,
        display::scanout_interface,
        static_cast<display::ScanoutDevice*>(&gpu)
    );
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
        static_cast<void>(remove_node(context));
        if (auto reset = gpu.reset(); !reset)
        {
            return reset;
        }
    }
    return status;
}

Status exit(NativeModuleContext& context)
{
    if (auto status = remove_node(context); !status)
    {
        return status;
    }
    if (auto status = native_module_withdraw_device(context, device_name); !status)
    {
        return status;
    }
    return gpu.reset();
}
} // namespace

OK_NATIVE_MODULE("virtio-gpu", "1", init, exit);
