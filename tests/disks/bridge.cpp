#include "../../modules/boot/recovery_disk.hpp"
#include "../../modules/boot/removable.hpp"

#include <cassert>
#include <cstring>
#include <string>

static std::string console;

extern "C" void ok_platform_console_write_char(char c)
{
    console += c;
}

namespace os::boot::media
{
struct Card final
    : driver::BlockDevice
    , drivers::Medium
{
    bool writable = true, pulled{}, swapped{}, broken{};
    u64 size = 32, next = 32;
    unsigned flushes{}, writes{};
    std::array<std::byte, 32 * 512> data{};

    Status check() override
    {
        return pulled || swapped ? Status::no_device() : Status{};
    }

    Status reopen() override
    {
        size = pulled ? 0 : next;
        swapped = pulled;
        return check();
    }

    driver::BlockGeometry geometry() const override
    {
        return {size, 512, writable};
    }

    Status read_blocks(u64 first, std::span<std::byte> out) override
    {
        if (!check())
        {
            return check();
        }
        assert(first + out.size() / 512 <= size);
        std::memcpy(out.data(), data.data() + first * 512, out.size());
        return {};
    }

    Status write_blocks(u64 first, std::span<const std::byte> in) override
    {
        if (!check())
        {
            return check();
        }
        ++writes;
        assert(writable && first + in.size() / 512 <= size);
        std::memcpy(data.data() + first * 512, in.data(), in.size());
        return {};
    }

    Status flush() override
    {
        ++flushes;
        return broken ? Status::io_error() : check();
    }
};

// Only its sync reaches the disk.
struct Volume final : Fixed
{
    Card* card{};

    std::string_view name() const override
    {
        return "volume";
    }

    Metadata metadata() const override
    {
        return fixed(NodeType::directory, 0755, 0, 2);
    }

    Result<FileBuffer> read(usize, usize) const override
    {
        return Status::is_directory();
    }

    Status write(usize, std::span<const std::byte>) override
    {
        return Status::is_directory();
    }

    Status sync() override
    {
        return card->flush() ? Status{} : Status::io_error();
    }
};

struct File final : Fixed
{
    Card* card{};

    std::string_view name() const override
    {
        return "note";
    }

    Metadata metadata() const override
    {
        return fixed(NodeType::regular, 0600, 512, 3);
    }

    Result<FileBuffer> read(usize, usize) const override
    {
        return Result<FileBuffer>{std::in_place};
    }

    Status write(usize, std::span<const std::byte> bytes) override
    {
        return card->write_blocks(1, bytes);
    }

    Status sync() override
    {
        return card->flush();
    }
};

inline Volume filesystem{};

// Exercise the real VFS boundary with only the filesystem provider substituted.
inline Status open_volume(const media_command& cmd)
{
    assert(cmd.fs == FS_EXFAT);
    owner = cmd.uid;
    volume = filesystem.card ? static_cast<Node*>(&filesystem) : &root;
    return {};
}

void check()
{
    Card card;
    assert(disks.append({&card, "usb3", "usb", 512, "Test", true}));
    directory = &root;
    auto& drive = drives[0];
    drive.present = true;
    drive.bytes.drive = drive.status.drive = &drive;
    drive.bytes.raw = true;
    describe(disks.entries[0], snapshots[0], false);
    drive.info = snapshots[0];
    std::array<std::byte, 512> boot{};
    std::memcpy(boot.data() + 3, "EXFAT   ", 8);
    boot[510] = std::byte{0x55};
    boot[511] = std::byte{0xaa};
    assert(!drive.bytes.write(0, boot));
    disks.selected = 1;
    disks.root = &card;
    assert(!drive.bytes.write(0, boot));
    disks.root = nullptr;
    disks.entries[0].removable = false;
    assert(!drive.bytes.write(0, boot));
    disks.entries[0].removable = true;
    card.writable = false;
    assert(!drive.bytes.write(0, boot));
    card.writable = true;
    assert(!drive.bytes.write(sizeof(card.data) - 1, boot));
    assert(drive.bytes.write(0, boot));
    drain(true);
    assert(!failure && !card.flushes);
    // The first failure stays for the verdict.
    drain(false);
    assert(failure.code() == StatusCode::busy);
    failure = {};
    drain(true);
    assert(failure && card.flushes == 1);
    assert(drive.bytes.read(0, 512).value().data[3] == boot[3]);
    media_command cmd{0, 0, sizeof(card.data), DISK_MOUNT, 0, 1000, FS_EXFAT};
    auto send = [&] { return drive.status.write(0, std::as_bytes(std::span{&cmd, 1})); };
    assert(!send());
    cmd.generation = 1;
    cmd.start = 512;
    assert(!send());
    cmd.start = 0;
    assert(send() && !drive.bytes.read(0, 1) && !drive.bytes.write(0, boot));
    cmd.generation = 2;
    cmd.action = DISK_EJECT;
    assert(!send());
    cmd.action = DISK_UNMOUNT;
    cmd.uid = 1001;
    assert(!send());
    cmd.uid = 1000;
    auto child = root.lookup_child_retained("usb3");
    assert(child && child.value()->metadata().uid == 1000 && !send());
    assert(child.value()->release() && send());
    cmd.action = DISK_EJECT;
    ++cmd.generation;
    card.size = 0;
    assert(!drive.bytes.read(0, 1) && !send());
    card.size = 32;
    assert(send() && card.flushes == 2 && !drive.bytes.read(0, 1) && !send());
}

// Everything after the first test's eject starts from a fresh reader.
struct Reader
{
    Card card;
    Drive& drive{drives[0]};
    std::array<std::byte, 512> boot{};

    explicit Reader(bool empty = false)
    {
        disks = {};
        assert(disks.append({&card, "usb3", "usb", 512, "Acme Stick 41", true, &card}));
        disks.selected = 1;
        failure = {};
        console.clear();
        filesystem.card = &card;
        std::memcpy(boot.data() + 3, "EXFAT   ", 8);
        boot[510] = std::byte{0x55};
        boot[511] = std::byte{0xaa};
        std::memcpy(card.data.data(), boot.data(), 512);
        if (empty)
        {
            card.pulled = card.swapped = true;
            card.size = 0;
        }
        drive.info = {};
        drive.ejected = drive.unwritten = false;
        drive.safe = drive.arrival = 0;
        drive.present = true;
        drive.introduce();
    }

    // As the disk worker opens it: a retained node.
    Node* open(const char* name)
    {
        auto file = root.lookup_child_retained(name);
        assert(file);
        return file.value();
    }

    media_info look()
    {
        media_info info{};
        auto bytes = drive.status.read(0, sizeof(info));
        assert(bytes && bytes.value().size == sizeof(info));
        std::memcpy(&info, bytes.value().data.data(), sizeof(info));
        return info;
    }

    Status send(unsigned action, u64 generation)
    {
        const media_command
            cmd{generation, 0, action == DISK_MOUNT ? drive.info.sectors * 512 : 0, action, 0, 1000, FS_EXFAT};
        return drive.status.write(0, std::as_bytes(std::span{&cmd, 1}));
    }
};

void exchange()
{
    Reader r;
    __builtin_memcpy(r.drive.bytes.file, ".raw00", 7);
    __builtin_memcpy(r.drive.status.file, ".info00", 8);
    const auto old = r.look();
    assert(old.sectors == 32 && !std::strcmp(old.model, "Acme Stick 41"));
    // A formatter holds the raw file while the card changes and others look.
    auto* raw = r.open(".raw00");
    assert(raw->write(512, r.boot) && r.card.writes == 1);
    r.card.swapped = true;
    r.card.next = 16;
    assert(r.look().generation == r.drive.info.generation && r.card.swapped);
    assert(raw->write(1024, r.boot).code() == StatusCode::no_device && !raw->sync() && r.card.writes == 1);
    assert(raw->release());
    // Now the new card opens as another disk under the same name.
    const auto next = r.look();
    assert(next.sectors == 16 && next.generation > old.generation && !r.drive.io.dirty());
    assert(console == "OK_MEDIA_LOST disk=usb3\n");
    assert(!r.send(DISK_MOUNT, old.generation) && r.drive.bytes.metadata().size == 16 * 512);
    assert(r.send(DISK_MOUNT, next.generation) && mounted == 0);
    // Under a mount nothing opens the next card, and the unmount says so.
    r.card.swapped = true;
    assert(r.look().mounted == 0 && r.look().owner == 1000 && r.card.swapped);
    const auto busy = r.drive.info.generation;
    assert(r.send(DISK_UNMOUNT, busy).code() == StatusCode::no_device && mounted < 0 && !volume);
    assert(!r.look().owner && !r.card.swapped);
    // A command for the last card finds the new one before anything is opened.
    r.card.swapped = true;
    assert(r.send(DISK_MOUNT, r.drive.info.generation).code() == StatusCode::no_device && mounted < 0);
    assert(r.send(DISK_MOUNT, r.look().generation) && r.send(DISK_UNMOUNT, r.drive.info.generation));

    Reader empty(true);
    const auto none = empty.look();
    assert(!none.sectors && empty.look().generation == none.generation);
    assert(!empty.drive.bytes.read(0, 1) && !empty.send(DISK_MOUNT, none.generation));
    empty.card.pulled = false;
    assert(empty.look().sectors == 32 && empty.drive.bytes.read(0, 1));
    empty.card.pulled = true;
    assert(!empty.look().sectors && !empty.drive.bytes.read(0, 1));
}

void vanish()
{
    // A pulled disk cannot veto the shutdown, whether it was mounted or written raw.
    for (bool mount : {true, false})
    {
        Reader r;
        if (mount)
        {
            assert(r.send(DISK_MOUNT, r.drive.info.generation));
        }
        else
        {
            assert(r.drive.bytes.write(0, r.boot));
        }
        r.card.pulled = true;
        drain(false);
        drain(true);
        assert(failure && console == "OK_MEDIA_LOST disk=usb3\n");
        if (mount)
        {
            assert(r.send(DISK_UNMOUNT, r.drive.info.generation).code() == StatusCode::no_device && mounted < 0);
        }
    }
    // One that is still there and refuses its flush stays an error, and mounted.
    Reader r;
    assert(r.send(DISK_MOUNT, r.drive.info.generation));
    r.card.broken = true;
    assert(r.send(DISK_UNMOUNT, r.drive.info.generation).code() == StatusCode::io_error && mounted == 0);
    drain(false);
    assert(failure.code() == StatusCode::io_error && console.empty());
    r.card.broken = false;
    assert(r.send(DISK_UNMOUNT, r.drive.info.generation) && mounted < 0);
}

void removal()
{
    Reader r(true);
    auto state = [](Changes& source)
    {
        auto result = source.read(0, sizeof(media_snapshot));
        assert(result && result.value().size == sizeof(media_snapshot));
        media_snapshot data;
        std::memcpy(&data, result.value().data.data(), sizeof(data));
        return data.slots[0];
    };
    assert(!state(scan).sectors);
    r.card.pulled = false;
    disks.entries[0].model = "Vendor Product SN07";
    assert(!state(changes).sectors);
    auto inserted = state(scan);
    assert(inserted.sectors && inserted.arrival == 1 && !std::strcmp(r.look().model, "Vendor Product SN07"));
    assert(r.send(DISK_MOUNT, inserted.review));
    File cached;
    cached.card = &r.card;
    auto* file = View::wrap(&cached).value();
    assert(file->read(0, 1) && file->write(0, r.boot));
    r.card.broken = true;
    assert(!file->sync() && pending);
    r.card.broken = false;
    assert(file->sync() && !pending);
    assert(state(scan).mounted);
    r.card.pulled = true;
    auto clean = state(scan);
    assert(!clean.sectors && !clean.unwritten && !clean.mounted);
    assert(!root.lookup_child_retained("usb3") && mounted == 0);
    assert(file->read(0, 1).status().code() == StatusCode::no_device);
    assert(file->write(0, r.boot).code() == StatusCode::no_device && !file->sync() && !file->query_metadata());
    r.card.pulled = false;
    assert(!state(scan).sectors && file->release());
    auto replacement = state(scan);
    assert(replacement.arrival > inserted.arrival && mounted < 0 && !r.send(DISK_EJECT, inserted.review));
    assert(r.send(DISK_MOUNT, replacement.review));
    file = View::wrap(&cached).value();
    assert(file->write(0, r.boot) && file->release());
    r.card.pulled = true;
    assert(state(scan).unwritten && mounted < 0);
    assert(console == "OK_MEDIA_LOST disk=usb3\n");
    r.card.pulled = false;
    auto again = state(scan);
    assert(r.send(DISK_EJECT, again.review));
    assert(!state(scan).sectors && state(scan).safe == again.arrival);
    r.card.pulled = true;
    assert(!state(scan).sectors);
    r.card.pulled = false;
    assert(state(scan).arrival > again.arrival);
}

void recovery()
{
    Reader r;
    RawDiskFileSystem raw;
    assert(raw.attach(r.card, "usb3"));
    auto target = raw.root().lookup_child_retained("usb3");
    assert(target && target.value()->write(0, r.boot) && raw.dirty());
    r.card.broken = true;
    assert(raw.drain().code() == StatusCode::io_error && raw.dirty() && !raw.lost);
    r.card.broken = false;
    r.card.pulled = true;
    assert(raw.drain() && raw.lost && !raw.dirty() && raw.drain());
    assert(console == "OK_MEDIA_LOST disk=usb3 unwritten=1\n");
    assert(!target.value()->write(0, r.boot) && raw.dirty());
    assert(target.value()->release());
}
} // namespace os::boot::media

int main()
{
    os::boot::media::check();
    os::boot::media::exchange();
    os::boot::media::vanish();
    os::boot::media::removal();
    os::boot::media::recovery();
}
