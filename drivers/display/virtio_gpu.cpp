// Native module "virtio-gpu": a 2D virtio-gpu scanout (the control queue
// only, polled). The framebuffer is module memory attached to the host
// resource as its backing; flush transfers the changed rectangle and flushes
// it. It is published as "virtio-gpu0" with the kernel's scanout interface
// (ok/display/device.hpp) and attached to seat0 by the boot glue.
//
// Virtio 1.2 section 5.7. virtio-gpu has no vblank; the kernel's software
// vblank paces presents.

#include "../virtio/transport.hpp"

#include <ok/core/module_abi.hpp>
#include <ok/display/device.hpp>

namespace
{
using namespace ok;
namespace vio = os::drivers::virtio;

constexpr u32 virtio_gpu_device = 16;
constexpr u32 width = 640, height = 480, pitch = width * 4;
constexpr u32 resource_id = 1;
constexpr u64 command_timeout_ns = 2'000'000'000;
constexpr u16 queue_size = 8;

enum : u32
{
    get_display_info = 0x0100,
    resource_create_2d = 0x0101,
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

// Zero-initialized at namespace scope so they stay in .bss, not in the
// module file.
Memory memory_{};
alignas(4096) u32 framebuffer_[width * height]{};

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
    Status initialize()
    {
        if (auto status = vio::discover(transport_, virtio_gpu_device, 0); !status) return status;
        if (auto status = arch::initialize_clock(); !status) return status;
        if (auto status = vio::negotiate(transport_); !status) return fail(status);
        memory_.control.available.flags = vio::little(u16{1}); // Polled: no interrupts.
        if (auto status = transport_.setup(0, queue_size, memory_.control.descriptors, &memory_.control.available,
                                           &memory_.control.used);
            !status)
            return fail(status);
        transport_.status(transport_.status() | vio::status_driver_ok);
        ready_ = true;

        auto request = header(get_display_info);
        if (auto status = submit(&request, sizeof(request), sizeof(DisplayInfo), response_ok_display_info); !status)
            return fail(status);
        Create2d create{header(resource_create_2d), vio::little(resource_id), vio::little(resource_format),
                        vio::little(width), vio::little(height)};
        if (auto status = submit(&create, sizeof(create), sizeof(Header), response_ok_nodata); !status)
            return fail(status);
        AttachBacking attach{header(resource_attach_backing), vio::little(resource_id), vio::little(u32{1}),
                             vio::little(vio::physical(framebuffer_)), vio::little(u32{sizeof(framebuffer_)}), 0};
        if (auto status = submit(&attach, sizeof(attach), sizeof(Header), response_ok_nodata); !status)
            return fail(status);
        return Status::success();
    }

    display::ScanoutMode mode() const override { return {width, height, pitch, 60000, false}; }
    u32 *framebuffer() override { return framebuffer_; }
    Status activate() override { return scanout(resource_id); }
    Status deactivate() override { return scanout(0); }
    Status flush(u32 x, u32 y, u32 w, u32 h) override
    {
        if (!ready_) return Status::no_device("virtio-gpu is not ready");
        if (x >= width || y >= height || !w || !h) return Status::success();
        if (w > width - x) w = width - x;
        if (h > height - y) h = height - y;
        Transfer transfer{header(transfer_to_host_2d), rect(x, y, w, h), vio::little(u64{y} * pitch + u64{x} * 4),
                          vio::little(resource_id), 0};
        if (auto status = submit(&transfer, sizeof(transfer), sizeof(Header), response_ok_nodata); !status)
            return status;
        Flush flush{header(resource_flush), rect(x, y, w, h), vio::little(resource_id), 0};
        return submit(&flush, sizeof(flush), sizeof(Header), response_ok_nodata);
    }
    Status reset()
    {
        ready_ = false;
        transport_.status(0);
        return Status::success();
    }

  private:
    Status scanout(u32 resource)
    {
        if (!ready_) return Status::no_device("virtio-gpu is not ready");
        SetScanout command{header(set_scanout), resource ? rect(0, 0, width, height) : rect(0, 0, 0, 0),
                           0, vio::little(resource)};
        return submit(&command, sizeof(command), sizeof(Header), response_ok_nodata);
    }
    // One request/response pair on the control queue, polled to completion.
    Status submit(const void *request, usize request_bytes, usize response_bytes, u32 expected)
    {
        if (request_bytes > memory_.request.size() || response_bytes > memory_.response.size())
            return Status::invalid_argument("virtio-gpu command exceeds its staging buffer");
        const auto *source = static_cast<const std::byte *>(request);
        for (usize index = 0; index < request_bytes; ++index) memory_.request[index] = source[index];
        for (auto &byte : memory_.response) byte = std::byte{};
        auto &ring = memory_.control;
        ring.descriptors[0] = {vio::little(vio::physical(memory_.request.data())),
                               vio::little(static_cast<u32>(request_bytes)), vio::little(vio::descriptor_next),
                               vio::little(u16{1})};
        ring.descriptors[1] = {vio::little(vio::physical(memory_.response.data())),
                               vio::little(static_cast<u32>(response_bytes)), vio::little(vio::descriptor_write), 0};
        ring.available.ring[available_ % queue_size] = 0;
        vio::barrier();
        *reinterpret_cast<volatile u16 *>(&ring.available.index) = vio::little(++available_);
        vio::barrier();
        transport_.notify(0);
        auto started = arch::monotonic_nanoseconds();
        if (!started) return started.status();
        for (;;)
        {
            vio::barrier();
            if (vio::little(*reinterpret_cast<volatile u16 *>(&ring.used.index)) != used_) break;
            auto now = arch::monotonic_nanoseconds();
            if (!now) return now.status();
            if (now.value() - started.value() > command_timeout_ns)
                return Status::io_error("virtio-gpu command timed out");
        }
        ++used_;
        transport_.acknowledge();
        Header answer{};
        auto *target = reinterpret_cast<std::byte *>(&answer);
        for (usize index = 0; index < sizeof(answer); ++index) target[index] = memory_.response[index];
        if (vio::little(answer.type) != expected) return Status::io_error("virtio-gpu refused a command");
        return Status::success();
    }
    Status fail(Status status)
    {
        ready_ = false;
        transport_.status(transport_.status() | vio::status_failed);
        return status;
    }

    vio::Transport transport_{};
    u16 available_{0}, used_{0};
    bool ready_{false};
};

VirtioGpu gpu;
constexpr std::string_view device_name{"virtio-gpu0"};

Status init(NativeModuleContext &context)
{
    if (auto status = gpu.initialize(); !status) return status;
    return native_module_publish_device(context, ModuleDeviceClass::display, device_name, display::scanout_interface,
                                        static_cast<display::ScanoutDevice *>(&gpu));
}

Status exit(NativeModuleContext &context)
{
    if (auto status = native_module_withdraw_device(context, device_name); !status) return status;
    return gpu.reset();
}
} // namespace

OK_NATIVE_MODULE("virtio-gpu", "1", init, exit);
