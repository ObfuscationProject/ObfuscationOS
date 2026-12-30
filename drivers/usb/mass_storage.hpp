#pragma once

#include "../module_interfaces.hpp"
#include "../storage/block_wait.hpp"
#include "../virtio/poll.hpp"
#include "configuration.hpp"

namespace os::drivers::usb
{
// Only one command outstanding. A stream ID is also the UAS task tag.
struct Pipes
{
    Endpoint command{}, status{}, input{}, output{};
    bool uas{}, streams{};
    u8 number{}, alternate{};

    bool select(const Interface& f, Speed speed)
    {
        if (f.kind != 8 || f.subclass != 6 || (f.protocol != 0x50 && f.protocol != 0x62))
        {
            return false;
        }
        *this = {};
        number = f.number;
        alternate = f.alternate;
        uas = f.protocol == 0x62;
        streams = uas && speed == Speed::super;
        for (usize i = 0; i < f.count; ++i)
        {
            auto e = f.endpoints[i];
            if ((e.attributes & 3) != 2)
            {
                continue;
            }
            if (!uas)
            {
                if (e.in())
                {
                    input = status = e;
                }
                else
                {
                    output = command = e;
                }
                continue;
            }
            if (e.pipe < 1 || e.pipe > 4 || e.in() != (e.pipe == 2 || e.pipe == 3)
                || (streams && e.pipe != 1 && (!e.streams || e.streams > 16)))
            {
                return false;
            }
            auto& target = e.pipe == 1 ? command : e.pipe == 2 ? status : e.pipe == 3 ? input : output;
            if (target.address)
            {
                return false;
            }
            target = e;
        }
        return command.address && status.address && input.address && output.address;
    }
};

using ok::u64;

// What a bulk transfer returns in place of a length. A stalled endpoint already
// runs again. Without the device nothing does.
inline constexpr usize bulk_gone = ~usize{} - 1, bulk_stalled = ~usize{};

struct Exchange
{
    usize data{}, status{};
};

struct Sense
{
    u8 key{}, code{}, qualifier{};

    // Becoming ready, waiting for a start command or busy with an operation.
    bool waits() const
    {
        return key == 2 && code == 4 && (qualifier == 1 || qualifier == 2 || qualifier == 7);
    }

    bool parse(const u8* p, usize n)
    {
        *this = {};
        const auto format = n ? p[0] & 0x7f : 0;
        // Deferred errors (71/73) say nothing about the current command.
        // They cannot authorize a repeat, even with a not-ready sense key.
        if (format == 0x70 && n >= 14)
        {
            *this = {static_cast<u8>(p[2] & 15), p[12], p[13]};
        }
        else if (format == 0x72 && n >= 4)
        {
            *this = {static_cast<u8>(p[1] & 15), p[2], p[3]};
        }
        return key != 0;
    }
};

// The device chose these bytes, and people read them before they erase a disk.
struct Label
{
    char text[40]{};
    u8 used{};

    void add(std::string_view part, bool tail = false)
    {
        while (!part.empty() && (part.back() == ' ' || !part.back()))
        {
            part.remove_suffix(1);
        }
        while (!part.empty() && part.front() == ' ')
        {
            part.remove_prefix(1);
        }
        const usize gap = used ? 1 : 0;
        if (part.empty() || used + gap >= sizeof(text))
        {
            return;
        }
        const usize room = sizeof(text) - used - gap;
        if (part.size() > room)
        {
            // Serial numbers of one series differ at the end.
            part = {part.data() + (tail ? part.size() - room : 0), room};
        }
        if (gap)
        {
            text[used++] = ' ';
        }
        for (const char c : part)
        {
            text[used++] = c >= 32 && c <= 126 ? c : '?';
        }
    }

    std::string_view view() const
    {
        return {text, used};
    }
};

// UAS uses the entire eight-byte SCSI address. Sort the addresses so
// device order does not depend on the order of a REPORT LUNS reply.
struct Units
{
    u64 addresses[disk_slots]{};
    usize count{1};

    void bulk(u8 maximum)
    {
        count = maximum < disk_slots ? maximum + 1 : 1;
        for (usize i = 0; i < count; ++i)
        {
            addresses[i] = i;
        }
    }

    void report(const u8* data, usize size)
    {
        if (size < 16)
        {
            return;
        }
        const u32 bytes = (u32{data[0]} << 24) | (u32{data[1]} << 16) | (u32{data[2]} << 8) | data[3];
        // A list longer than the allocation is legal. Never parse a short entry.
        if (!bytes || bytes % 8 || (bytes > size - 8 && size != 8 + 8 * disk_slots))
        {
            return;
        }
        count = 0;
        for (usize i = 0; i < bytes && i < disk_slots * 8; i += 8)
        {
            u64 address = 0;
            for (usize j = 0; j < 8; ++j)
            {
                address = (address << 8) | data[8 + i + j];
            }
            usize pos = 0;
            while (pos < count && addresses[pos] < address)
            {
                ++pos;
            }
            if (pos < count && addresses[pos] == address)
            {
                continue;
            }
            for (usize j = count++; j > pos; --j)
            {
                addresses[j] = addresses[j - 1];
            }
            addresses[pos] = address;
        }
    }
};

template <class Bus>
class Disk final
    : public BlockDriver
    , public ok::driver::BlockDevice
    , public Medium
{
    using Status = ok::Status;

public:
    std::string_view model() const override
    {
        return label_.view();
    }

    Medium* medium() override
    {
        return this;
    }

    Status check() override
    {
        Guard lock(*bus_);
        if (!lock)
        {
            return Status::busy();
        }
        if (!ready())
        {
            return Status::no_device();
        }
        const u8 cdb[16]{};
        return readiness(command(cdb, 6, nullptr, 0, false));
    }

    Status reopen() override
    {
        Guard lock(*bus_);
        if (!lock)
        {
            return Status::busy();
        }
        if (!present())
        {
            return Status::no_device();
        }
        const auto status = open();
        return status.code() == ok::StatusCode::busy ? Status::no_device("medium not ready") : status;
    }

    ok::driver::BlockDevice& device() override
    {
        return *this;
    }

    // After the host's stop this is what the disk's last flush returned.
    Status shutdown_capability() const override
    {
        return flushed_;
    }

    // Only the storage seal asks this. The disk then outlives the host's own
    // stop: the seal writes the last journal blocks and ends the disk itself.
    Status preflight_shutdown() const override
    {
        sealed_ = true;
        return {};
    }

    Status stop_shutdown() override
    {
        // The kernel repeats a refused phase. A stopped CPU could hold the
        // host gate for good, so nothing waits here.
        const auto status = try_eject();
        if (status.code() == ok::StatusCode::busy)
        {
            return status;
        }
        const auto host = bus_->disk_sealed();
        return status ? host : status;
    }

    bool sealed() const
    {
        return sealed_;
    }

    void discover(Bus& bus, usize index, u64 generation, Pipes pipes, Units& units)
    {
        bus_ = &bus;
        index_ = index;
        generation_ = generation;
        pipes_ = pipes;
        online_ = true;
        u8 data[8 + 8 * disk_slots]{};
        const u8 cdb[16]{0xa0, 0, 0, 0, 0, 0, 0, 0, 0, sizeof(data)};
        usize got = 0;
        if (command(cdb, 12, data, sizeof(data), true, &got))
        {
            units.report(data, got);
        }
    }

    bool probe(Bus& bus, usize index, u64 generation, Pipes pipes, std::string_view serial = {}, u64 lun = 0)
    {
        bus_ = &bus;
        index_ = index;
        generation_ = generation;
        pipes_ = pipes;
        online_ = true;
        lun_ = lun;
        identify(serial);
        auto status = open();
        for (unsigned n = 0; status.code() == ok::StatusCode::busy && n < 100 && bus_->pause(); ++n)
        {
            status = open();
        }
        // An empty reader is a disk too: a card can come later.
        proven_ = present()
                  && (status || status.code() == ok::StatusCode::no_device || status.code() == ok::StatusCode::busy);
        return proven_;
    }

    ok::driver::BlockGeometry geometry() const override
    {
        return geometry_;
    }

    void removed()
    {
        online_ = false;
    }

    Status read_blocks(u64 first, std::span<std::byte> bytes) override
    {
        return transfer(first, bytes.data(), nullptr, bytes.size());
    }

    Status write_blocks(u64 first, std::span<const std::byte> bytes) override
    {
        return transfer(first, nullptr, bytes.data(), bytes.size());
    }

    Status flush() override
    {
        Guard lock(*bus_);
        if (!lock)
        {
            return Status::busy();
        }
        return readiness(sync());
    }

    Status eject()
    {
        return wait_for_slot([&] { return try_eject(); });
    }

private:
    Status try_eject()
    {
        Guard lock(*bus_);
        if (!lock)
        {
            return Status::busy();
        }
        if (ready())
        {
            flushed_ = readiness(sync());
            if (!flushed_ && flushed_.code() != ok::StatusCode::no_device)
            {
                return flushed_;
            }
            flushed_ = {};
        }
        removed();
        return {};
    }

    // Unlike a host gate refusal, NOT READY comes from the medium. Bound
    // this episode across attempts, without keeping the host gate taken.
    Status readiness(Status status)
    {
        if (status.code() != ok::StatusCode::busy)
        {
            waiting_ = false;
            return status;
        }
        const auto now = ok::arch::monotonic_nanoseconds();
        if (!now)
        {
            return Status::io_error("USB disk readiness clock unavailable");
        }
        if (!waiting_)
        {
            waiting_ = true;
            since_ = now.value();
            readiness_clock_ = {since_};
        }
        else if (now.value() - since_ >= disk_request_ns || readiness_clock_.expired(now.value()))
        {
            return Status::io_error("USB disk stayed not ready");
        }
        return status;
    }

    Status sync()
    {
        if (!ready())
        {
            return Status::no_device();
        }
        if (uncached_)
        {
            const u8 ready[16]{};
            return command(ready, 6, nullptr, 0, false);
        }
        // A write-protected medium has nothing to flush, but it can be gone.
        const bool writable = geometry_.writable;
        const u8 cdb[16]{static_cast<u8>(writable ? 0x35 : 0)};
        const auto status = command(cdb, writable ? 10 : 6, nullptr, 0, false);
        if (status.code() == ok::StatusCode::unsupported && writable)
        {
            uncached_ = true;
            return {};
        }
        return status;
    }

    bool present() const
    {
        return online_ && bus_->attached(index_, generation_);
    }

    bool ready() const
    {
        return opened_ && present();
    }

    // The next card must not see a request that was meant for this one.
    Status lose()
    {
        opened_ = doubt_ = waiting_ = false;
        return Status::no_device("medium removed or changed");
    }

    void identify(std::string_view serial)
    {
        u8 data[68]{}, cdb[16]{0x12, 0, 0, 0, 36};
        usize got = 0;
        if (command(cdb, 6, data, 36, true, &got) && got >= 32)
        {
            const auto* text = reinterpret_cast<const char*>(data);
            label_.add({text + 8, 8});
            label_.add({text + 16, 16});
        }
        // Many sticks do not survive a vital product page, so only UAS is asked.
        const u8 page[16]{0x12, 1, 0x80, 0, 64};
        if (pipes_.uas && command(page, 6, data, 64, true, &got) && got > 4 && data[1] == 0x80 && data[3] <= got - 4)
        {
            for (usize i = 0; i < data[3]; ++i)
            {
                if (data[4 + i] > ' ')
                {
                    serial = {reinterpret_cast<const char*>(data) + 4, data[3]};
                }
            }
        }
        label_.add(serial, true);
    }

    Status measure(ok::driver::BlockGeometry& out)
    {
        u8 capacity[32]{}, cdb[16]{0x25};
        if (auto status = command(cdb, 10, capacity, 8, true); !status)
        {
            return status;
        }
        u64 last = big(capacity, 4);
        u64 size = big(capacity + 4, 4);
        if (last == 0xffffffffu)
        {
            u8 read16[16]{0x9e, 0x10};
            read16[13] = 32;
            if (auto status = command(read16, 16, capacity, 32, true); !status)
            {
                return status;
            }
            last = big(capacity, 8);
            size = big(capacity + 8, 4);
        }
        if (size < 512 || size > 4096 || (size & (size - 1)) || last == ~u64{})
        {
            return Status::invalid_argument("disk capacity");
        }
        out = {last + 1, static_cast<u32>(size), true};
        return {};
    }

    Status open()
    {
        opened_ = doubt_ = waiting_ = false;
        uncached_ = false;
        geometry_ = {0, 512, false};
        const u8 cdb[16]{};
        const auto status = command(cdb, 6, nullptr, 0, false);
        if (!status)
        {
            return status;
        }
        ok::driver::BlockGeometry found;
        if (auto measured = measure(found); !measured)
        {
            return measured;
        }
        // The page list and length that every stick has met before.
        u8 mode[192]{};
        const u8 protection[16]{0x1a, 0, 0x3f, 0, sizeof(mode)};
        usize got = 0;
        const auto asked = command(protection, 6, mode, sizeof(mode), true, &got);
        if (!asked && (asked.code() == ok::StatusCode::no_device || asked.code() == ok::StatusCode::busy))
        {
            return asked;
        }
        found.writable = !asked || got < 3 || !(mode[2] & 0x80);
        geometry_ = found;
        opened_ = true;
        return {};
    }

    // The disk was reset or not ready for a while. It goes on only with the
    // medium it had.
    Status verify()
    {
        doubt_ = false;
        verifying_ = true;
        const auto status = compare();
        verifying_ = false;
        return status;
    }

    Status compare()
    {
        const u8 cdb[16]{};
        Sense sense;
        Status status;
        for (unsigned n = 0; n < 4; ++n)
        {
            usize moved = 0;
            status = ask(cdb, 6, nullptr, 0, false, moved, sense);
            if (status || !online_ || sense.key != 6 || sense.code == 0x28 || sense.code == 0x3a)
            {
                break;
            }
        }
        if (!online_ || sense.code == 0x3a || (sense.key == 6 && sense.code == 0x28))
        {
            return lose();
        }
        if (sense.waits())
        {
            doubt_ = true;
            return Status::busy("disk becoming ready");
        }
        if (!status)
        {
            doubt_ = true;
            return status;
        }
        ok::driver::BlockGeometry found;
        if (auto status = measure(found); !status)
        {
            doubt_ = opened_;
            return status;
        }
        return found.block_count == geometry_.block_count && found.block_size == geometry_.block_size ? Status{}
                                                                                                      : lose();
    }

    static u64 big(const u8* data, usize length)
    {
        u64 v = 0;
        for (usize i = 0; i < length; ++i)
        {
            v = (v << 8) | data[i];
        }
        return v;
    }

    Status transfer(u64 first, std::byte* out, const std::byte* in, usize bytes)
    {
        usize at = 0;
        auto resume = [&] { return transfer_from(first, out, in, bytes, at); };
        auto status = resume();
        // Only the driver knows how much was completed. Never refuse
        // the whole request once a prefix has been transferred.
        return at && slot_refused(status) ? wait_for_slot(resume) : status;
    }

    Status transfer_from(u64 first, std::byte* out, const std::byte* in, usize bytes, usize& at)
    {
        Guard lock(*bus_);
        if (!lock)
        {
            return Status::busy();
        }
        if (!ready())
        {
            return Status::no_device();
        }
        if (in && !geometry_.writable)
        {
            return Status::denied("write-protected medium");
        }
        const auto size = geometry_.block_size;
        if (!bytes || bytes % size || bytes > 1024 * 1024 || first >= geometry_.block_count
            || bytes / size > geometry_.block_count - first)
        {
            return Status::invalid_argument();
        }
        first += at / size;
        while (at < bytes)
        {
            const u32 n = bytes - at > sizeof(buffer_) ? sizeof(buffer_) : bytes - at;
            const bool wide = first + n / size - 1 > 0xffffffffull;
            u8 cdb[16]{};
            cdb[0] = wide ? (out ? 0x88 : 0x8a) : (out ? 0x28 : 0x2a);
            auto lba = first;
            for (usize i = wide ? 9 : 5; i >= 2; --i)
            {
                cdb[i] = static_cast<u8>(lba);
                lba >>= 8;
            }
            cdb[wide ? 13 : 8] = n / size;
            if (in)
            {
                for (usize i = 0; i < n; ++i)
                {
                    buffer_[i] = static_cast<u8>(in[at + i]);
                }
            }
            if (auto status = readiness(command(cdb, wide ? 16 : 10, buffer_, n, out != nullptr)); !status)
            {
                return status;
            }
            if (out)
            {
                for (usize i = 0; i < n; ++i)
                {
                    out[at + i] = std::byte{buffer_[i]};
                }
            }
            first += n / size;
            at += n;
        }
        return {};
    }

    // `received` allows a short answer. Every other command moves all its bytes.
    Status command(const u8* cdb, u8 length, u8* data, u32 size, bool read, usize* received = nullptr)
    {
        for (unsigned attempt = 0; attempt < 4; ++attempt)
        {
            if (doubt_)
            {
                if (auto same = verify(); !same)
                {
                    return same;
                }
            }
            usize moved = 0;
            Sense sense;
            const auto status = ask(cdb, length, data, size, read, moved, sense);
            if (status)
            {
                if (received)
                {
                    *received = moved;
                    return {};
                }
                return moved == size ? status : Status::io_error("short disk transfer");
            }
            if (!online_)
            {
                return status;
            }
            // As a unit attention it can also tell of the time before the card came.
            if (sense.code == 0x3a && (sense.key != 6 || opened_))
            {
                return lose();
            }
            if (sense.key == 6 && sense.code == 0x28 && opened_)
            {
                return lose();
            }
            if (!read && moved)
            {
                doubt_ = opened_;
                return Status::io_error("uncertain USB disk write");
            }
            if (sense.key == 6)
            {
                doubt_ = opened_ && !verifying_;
                continue;
            }
            if (sense.waits())
            {
                doubt_ = opened_;
                if (sense.qualifier == 2)
                {
                    const u8 start[16]{0x1b, 1, 0, 0, 1};
                    if (auto started = ask(start, 6, nullptr, 0, false, moved, sense); !started && !sense.waits())
                    {
                        if (sense.code == 0x3a || (sense.key == 6 && sense.code == 0x28 && opened_))
                        {
                            return lose();
                        }
                        return started;
                    }
                }
                return Status::busy("disk becoming ready");
            }
            return sense.key == 5 && sense.code == 0x20 && !sense.qualifier ? Status::unsupported() : status;
        }
        return Status::io_error("disk keeps asking for attention");
    }

    enum class Reply : u8
    {
        good,
        refused,
        broken,
        lost
    };

    // One command and, when the disk refused it, the reason.
    Status ask(const u8* cdb, u8 length, u8* data, u32 size, bool read, usize& moved, Sense& sense)
    {
        sense = {};
        moved = 0;
        auto reply = pipes_.uas ? attached_scsi(cdb, length, data, size, read, moved, sense)
                                : bulk_only(cdb, length, data, size, read, moved);
        if (reply == Reply::refused && !pipes_.uas)
        {
            u8 bytes[18]{};
            const u8 request[16]{3, 0, 0, 0, sizeof(bytes)};
            usize got = 0;
            const auto answer = bulk_only(request, 6, bytes, sizeof(bytes), true, got);
            if (answer == Reply::good)
            {
                sense.parse(bytes, got);
            }
            else if (answer == Reply::lost)
            {
                reply = answer;
            }
        }
        if (reply == Reply::lost)
        {
            removed();
            return Status::no_device();
        }
        // A recovered error is a warning about a command that worked.
        if (reply == Reply::good || (sense.key == 1 && moved == size))
        {
            return {};
        }
        return Status::io_error();
    }

    u64 patience() const
    {
        return proven_ ? disk_request_ns : disk_probe_ns;
    }

    usize send(Endpoint ep, u8* bytes, usize n)
    {
        if (!present())
        {
            return bulk_gone;
        }
        const auto result = bus_->bulk(index_, ep, {bytes, n}, pipes_.streams && ep.pipe != 1, patience());
        return !present() || (result > n && result != bulk_stalled) ? bulk_gone : result;
    }

    Reply attached_scsi(const u8* cdb, u8 length, u8* data, u32 size, bool read, usize& moved, Sense& sense)
    {
        const auto& p = pipes_;
        u8 header[32]{1, 0, 0, 1}, response[112]{};
        for (usize i = 0; i < 8; ++i)
        {
            header[8 + i] = static_cast<u8>(lun_ >> (56 - i * 8));
        }
        for (usize i = 0; i < length; ++i)
        {
            header[16 + i] = cdb[i];
        }
        if (send(p.command, header, 32) != 32)
        {
            return Reply::lost;
        }
        usize got = 0;
        if (size && !p.streams)
        {
            got = send(p.status, response, sizeof(response));
            if (got > sizeof(response) || got < 4 || big(response + 2, 2) != 1
                || (response[0] != 3 && (got != 4 || response[0] != (read ? 6 : 7))))
            {
                return Reply::lost;
            }
        }
        if (response[0] != 3)
        {
            if (size)
            {
                // A disk that fails skips the rest of the data, so listen for both.
                const auto both = present() ? bus_->exchange(
                                                  index_,
                                                  read ? p.input : p.output,
                                                  {data, size},
                                                  p.status,
                                                  response,
                                                  p.streams,
                                                  patience()
                                              )
                                            : Exchange{0, bulk_gone};
                moved = both.data;
                got = present() ? both.status : bulk_gone;
            }
            else
            {
                got = send(p.status, response, sizeof(response));
            }
        }
        if (got > sizeof(response) || got < 16 || moved > size || response[0] != 3 || big(response + 2, 2) != 1)
        {
            return Reply::lost;
        }
        const auto held = big(response + 14, 2);
        sense.parse(response + 16, held < got - 16 ? held : got - 16);
        return response[6] || response[7] ? Reply::refused : Reply::good;
    }

    // Bulk-Only Transport, 5.3.4 and 6.7.
    Reply reset()
    {
        return present() && bus_->reset_storage(index_, pipes_) && present() ? Reply::broken : Reply::lost;
    }

    Reply bulk_only(const u8* cdb, u8 length, u8* data, u32 size, bool read, usize& moved)
    {
        const auto& p = pipes_;
        u8 header[31]{0x55, 0x53, 0x42, 0x43}, response[13]{};
        ++tag_;
        auto t = tag_, s = size;
        for (unsigned i = 0; i < 4; ++i)
        {
            header[4 + i] = static_cast<u8>(t);
            t >>= 8;
            header[8 + i] = static_cast<u8>(s);
            s >>= 8;
        }
        header[12] = read ? 128 : 0;
        header[13] = static_cast<u8>(lun_);
        header[14] = length;
        for (usize i = 0; i < length; ++i)
        {
            header[15 + i] = cdb[i];
        }
        if (const auto sent = send(p.command, header, sizeof(header)); sent != sizeof(header))
        {
            return sent == bulk_gone ? Reply::lost : reset();
        }
        const auto got = size ? send(read ? p.input : p.output, data, size) : 0;
        if (got == bulk_gone)
        {
            return Reply::lost;
        }
        auto answer = send(p.status, response, sizeof(response));
        if (answer == bulk_stalled)
        {
            answer = send(p.status, response, sizeof(response));
        }
        if (answer == bulk_gone)
        {
            return Reply::lost;
        }
        const auto residue = le16(response + 8) + (u32{le16(response + 10)} << 16);
        if (answer != sizeof(response) || big(response, 4) != 0x55534253 || big(response + 4, 4) != big(header + 4, 4)
            || response[12] > 1 || residue > size)
        {
            return reset();
        }
        if (!read && size && response[12]
            && ((got == bulk_stalled && !residue) || (got != bulk_stalled && got != size - residue)))
        {
            // Inconsistent transfer counts cannot prove a write was refused.
            return Reply::broken;
        }
        // A stalled data phase counts as far as the disk admits to it.
        moved = got != bulk_stalled ? got : residue ? size - residue : 0;
        if (moved > size - residue)
        {
            moved = size - residue;
        }
        return response[12] ? Reply::refused : Reply::good;
    }

    Bus* bus_{};
    usize index_{};
    u64 generation_{}, lun_{};
    // Attached, with the medium that its users know, and still to be compared.
    bool online_{}, opened_{}, doubt_{};
    bool verifying_{}, proven_{}, uncached_{}, waiting_{};
    u64 since_{};
    detail::PollLimit readiness_clock_{};
    Status flushed_{};
    Label label_{};
    mutable bool sealed_{};
    u32 tag_{};
    Pipes pipes_{};
    ok::driver::BlockGeometry geometry_{};
    u8 buffer_[4096]{};
};
} // namespace os::drivers::usb
