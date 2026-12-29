#include "../../modules/boot/removable.hpp"

#include <cassert>
#include <cstring>

namespace os::boot::media
{
struct Card final : driver::BlockDevice
{
    bool writable = true;
    u64 size = 32;
    unsigned flushes{};
    std::array<std::byte, 32 * 512> data{};

    driver::BlockGeometry geometry() const override
    {
        return {size, 512, writable};
    }

    Status read_blocks(u64 first, std::span<std::byte> out) override
    {
        assert(first + out.size() / 512 <= size);
        std::memcpy(out.data(), data.data() + first * 512, out.size());
        return {};
    }

    Status write_blocks(u64 first, std::span<const std::byte> in) override
    {
        assert(writable && first + in.size() / 512 <= size);
        std::memcpy(data.data() + first * 512, in.data(), in.size());
        return {};
    }

    Status flush() override
    {
        ++flushes;
        return {};
    }
};

// Exercise the real VFS boundary with only the filesystem provider substituted.
inline Status open_volume(const media_command& cmd)
{
    assert(cmd.fs == FS_EXFAT);
    owner = cmd.uid;
    volume = &root;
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
    assert(!drain(true) && !card.flushes);
    assert(drain(false) && drain(true) && card.flushes == 1);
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
} // namespace os::boot::media

int main()
{
    os::boot::media::check();
}
