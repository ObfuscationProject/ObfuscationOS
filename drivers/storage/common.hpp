#pragma once

#include <ok/arch/clock.hpp>
#include <ok/core/module_services.hpp>
#include "../module_interfaces.hpp"
#include "../module_lifecycle.hpp"
#include "../pci/pci.hpp"
#include "../virtio/block.hpp"
#include "../virtio/io.hpp"
#include "../virtio/poll.hpp"

#include <new>

namespace os::drivers::storage
{
using namespace ok;
using detail::Kind;
using driver::BlockLimits;
using driver::BlockTransfer;
using virtio::barrier;
using virtio::little;
constexpr u64 ms = 1'000'000;
constexpr usize page = 4096, batch = 4;
constexpr usize disk_limit = 16;

inline u16 word(const u8* p)
{
    return static_cast<u16>(p[0] | (p[1] << 8));
}

inline u32 dword(const u8* p)
{
    return word(p) | (u32{word(p + 2)} << 16);
}

inline u64 qword(const u8* p)
{
    return dword(p) | (u64{dword(p + 4)} << 32);
}

struct Memory
{
    DmaCoherentBuffer buffer{};

    u64 bus(usize offset = 0) const
    {
        return buffer.bus + offset;
    }

    u8* data(usize offset = 0) const
    {
        return static_cast<u8*>(buffer.cpu) + offset;
    }

    template <class Io>
    Status allocate(Io& io, usize bytes, unsigned bits)
    {
        auto result = io.allocate(bytes, bits);
        if (!result)
        {
            return result.status();
        }
        buffer = result.value();
        const u64 mask = bits == 64 ? ~u64{} : 0xffffffffu;
        if (!buffer.cpu || buffer.size < bytes || (reinterpret_cast<uptr>(buffer.cpu) & (page - 1))
            || (bus() & (page - 1)) || bus() > mask || bytes - 1 > mask - bus())
        {
            return Status::fault("invalid storage DMA range");
        }
        __builtin_memset(data(), 0, bytes);
        return {};
    }

    template <class Io>
    Status release(Io& io)
    {
        if (buffer.cpu)
        {
            if (auto status = io.release(buffer); !status)
            {
                return status;
            }
            buffer = {};
        }
        return {};
    }
};

class Hardware
{
public:
    pci::Function pci{};
    NativeModuleContext context{};

    static u32 cpu()
    {
        return smp::current_cpu();
    }

    uptr base{};

    u32 read(u32 offset) const
    {
        return virtio::read<u32>(base + offset);
    }

    void write(u32 offset, u32 value)
    {
        virtio::write<u32>(base + offset, value);
    }

    Result<DmaCoherentBuffer> allocate(usize bytes, unsigned bits)
    {
        return native_module_dma_allocate_coherent(context, bytes, bits == 64 ? ~u64{} : 0xffffffffu);
    }

    Status release(const DmaCoherentBuffer& buffer)
    {
        return native_module_dma_free_coherent(buffer);
    }

    template <class Action>
    Status locked(Action action, bool nonblocking = false)
    {
        auto& gate = irq_.request_gate();
        if (nonblocking)
        {
            return detail::request_capability(gate, action);
        }
        const interrupt::DeviceBinding::RequestGate::Guard guard(gate);
        return guard.status() ? action() : guard.status();
    }

    static Result<u64> now()
    {
        return arch::monotonic_nanoseconds();
    }

    bool service(const detail::DeviceSignal& signal)
    {
        return detail::service_block_irqs(irq_, signal);
    }

    template <class Ready>
    bool service_queue(Ready ready)
    {
        if (detail::spin_takes_lines && smp::spin_service)
        {
            // The handler harvests by itself. A signal kept here would hide lost interrupts.
            const bool driven = detail::drain_block_irqs() && detail::check_block_signal(signal_);
            static_cast<void>(signal_.take());
            return driven;
        }
        bool driven = true;
        static_cast<void>(locked(
            [&]
            {
                driven = detail::service_block_irqs(irq_, signal_, ready);
                static_cast<void>(signal_.take());
                return Status{};
            },
            true
        ));
        return driven;
    }

    template <class Controller>
    bool bind(Controller& controller)
    {
        if (irq_.bound() || !interrupt::platform_irqs_started())
        {
            return irq_.bound();
        }
        controller_ = &controller;
        service_ = [](void* device) { static_cast<Controller*>(device)->interrupt(); };
        const auto line = pci.interrupt_line();
        if (!line || !interrupt::bind_device_irq(irq_, line.value().line, line.value().trigger))
        {
            return false;
        }
        pci.enable_interrupts();
        return true;
    }

    Status detach()
    {
        return detail::detach_device(irq_);
    }

    template <class Ready>
    Status wait(Ready ready, u64 timeout, bool use_irq = false)
    {
        constexpr detail::WaitSubject subject{"storage clock regressed", "storage timeout"};
        const auto clock = [] { return arch::monotonic_nanoseconds(); };
        auto start = clock();
        if (!start)
        {
            return start.status();
        }
        if (use_irq)
        {
            interrupt::DeviceCompletion completion{irq_};
            if (completion.interrupt_mode())
            {
                auto status = detail::wait_until(
                    subject,
                    ready,
                    [&] { return signal_.take(); },
                    clock,
                    start.value(),
                    timeout,
                    [&] { return signal_.pending() || completion.wait(); }
                );
                interrupt::count_device_wait(completion);
                return status;
            }
        }
        return detail::poll_until(subject, ready, clock, start.value(), timeout);
    }

    Status delay(u64 duration)
    {
        auto start = arch::monotonic_nanoseconds();
        if (!start)
        {
            return start.status();
        }
        return wait(
            [&]
            {
                auto now = arch::monotonic_nanoseconds();
                return now && now.value() >= start.value() && now.value() - start.value() >= duration;
            },
            2 * duration
        );
    }

private:
    static void handle_irq(void* context, interrupt::IrqLine)
    {
        auto& io = *static_cast<Hardware*>(context);
        io.service_(io.controller_);
        io.signal_.raise();
    }

    void* controller_{};
    void (*service_)(void*){};
    detail::DeviceSignal signal_{};
    interrupt::DeviceIrq<interrupt::DeviceWait::block> irq_{*this, &Hardware::handle_irq};
};

enum class Op
{
    read,
    write,
    flush
};

struct Media
{
    u32 id{};
    u32 bytes{};
    u64 blocks{};
    bool writable{};
    char model[40]{};
    bool removable{};

    bool operator==(const Media&) const = default;
};

// A partial native write holds exclusive admission across both commands.
struct Transfer : detail::BlockSlot
{
    Media disk{};
    u64 lba{};
    usize skip{}, bytes{};
    bool merging{}, exclusive{};

    void prepare(Media media, BlockTransfer transfer)
    {
        disk = media;
        request = transfer;
        lba = disk.bytes == page ? transfer.first_block >> 3 : transfer.first_block;
        skip = disk.bytes == page && transfer.kind != Kind::flush ? (transfer.first_block & 7) * 512 : 0;
        const usize size = transfer.in.size() + transfer.out.size();
        bytes = (skip + size + disk.bytes - 1) & ~usize(disk.bytes - 1);
        merging = transfer.kind == Kind::write && bytes != size;
        exclusive = merging || transfer.barrier();
    }

    Kind command(u8* buffer) const
    {
        if (merging)
        {
            return Kind::read;
        }
        if (request.kind == Kind::write)
        {
            __builtin_memcpy(buffer + skip, request.in.data(), request.in.size());
        }
        return request.kind;
    }
};

template <class Controller>
class Volume final
    : public driver::BlockDevice
    , public driver::BlockQueue
{
public:
    Disk attach(Controller& controller, Media media)
    {
        owner_ = &controller;
        media_ = media;
        usize used = 0;
        auto decimal = [&](u32 value)
        {
            char digits[10];
            usize count = 0;
            do
            {
                digits[count++] = static_cast<char>('0' + value % 10);
                value /= 10;
            } while (value);
            while (count)
            {
                name_[used++] = digits[--count];
            }
        };
        for (const auto c : Controller::prefix)
        {
            name_[used++] = c;
        }
        decimal(controller.io.pci.devfn());
        name_[used++] = Controller::separator;
        decimal(media.id);
        return {
            this,
            {name_, used},
            Controller::name,
            media.bytes,
            {media_.model, sizeof(media_.model)},
            media.removable
        };
    }

    driver::BlockGeometry geometry() const override
    {
        return {media_.bytes == page ? media_.blocks << 3 : media_.blocks, 512, media_.writable};
    }

    driver::BlockQueue* block_queue() override
    {
        return this;
    }

    BlockLimits limits() const override
    {
        return owner_->limits(media_);
    }

    Result<u64> submit(BlockTransfer request) override
    {
        if (auto status = detail::validate_transfer(request, limits(), geometry()); !status)
        {
            return status;
        }
        Transfer transfer;
        transfer.prepare(media_, request);
        return owner_->submit(transfer);
    }

    Result<bool> poll_tag(u64 tag) override
    {
        return owner_->poll_tag(media_, tag);
    }

    driver::BlockIoStats io_stats() const override
    {
        return stats_;
    }

    Status read_blocks(u64 first, std::span<std::byte> out) override
    {
        return transfer(Op::read, first, out.size(), out.data(), nullptr);
    }

    Status write_blocks(u64 first, std::span<const std::byte> in) override
    {
        return transfer(Op::write, first, in.size(), nullptr, in.data());
    }

    Status flush() override
    {
        return transfer(Op::flush, 0, 0, nullptr, nullptr);
    }

private:
    Status transfer(Op op, u64 sector, usize size, std::byte* out, const std::byte* in)
    {
        const auto capacity = geometry().block_count;
        if (op != Op::flush && (!size || size % 512 || sector >= capacity || size / 512 > capacity - sector))
        {
            return Status::invalid_argument("invalid disk range");
        }
        if (op != Op::read && !media_.writable)
        {
            return Status::denied("read-only disk");
        }
        return owner_->synchronous(
            media_,
            [&]() -> Status
            {
                if (!owner_->available(media_))
                {
                    return Status::no_device("disk controller offline");
                }
                if (op == Op::flush)
                {
                    return owner_->execute(media_, op, 0, 0);
                }
                for (usize offset = 0; offset < size;)
                {
                    const bool large = media_.bytes == page;
                    const auto lba = large ? sector >> 3 : sector;
                    const auto skip = large ? static_cast<usize>(sector & 7) * 512 : 0;
                    const auto partial = skip || size - offset < media_.bytes;
                    const usize whole = (size - offset) & ~usize(media_.bytes - 1);
                    const usize bytes = partial ? media_.bytes : whole < owner_->limit() ? whole : owner_->limit();
                    const usize take = size - offset < bytes - skip ? size - offset : bytes - skip;
                    auto* data = owner_->data(media_) + skip;
                    if (op == Op::read || partial)
                    {
                        if (auto status = owner_->execute(media_, Op::read, lba, bytes); !status)
                        {
                            ++stats_.errors;
                            return status;
                        }
                    }
                    if (op == Op::read)
                    {
                        __builtin_memcpy(out + offset, data, take);
                    }
                    else
                    {
                        __builtin_memcpy(data, in + offset, take);
                        if (auto status = owner_->execute(media_, Op::write, lba, bytes); !status)
                        {
                            ++stats_.errors;
                            return status;
                        }
                    }
                    sector += take / 512;
                    offset += take;
                }
                if (op == Op::read)
                {
                    ++stats_.read_operations;
                    stats_.bytes_read += size;
                }
                else
                {
                    ++stats_.write_operations;
                    stats_.bytes_written += size;
                }
                return {};
            }
        );
    }

    Controller* owner_{};
    Media media_{};
    char name_[24]{};
    driver::BlockIoStats stats_{};
};
} // namespace os::drivers::storage
