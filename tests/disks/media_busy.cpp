// One memory disk behind the boot, VFS and formatter code. The mounted
// filesystem is a double whose sync reaches the real partition view.
#include <ok/interrupt/platform.hpp>
#include "../../modules/boot/removable.hpp"
#include "../../modules/boot/setup.hpp"
#if __has_include(<ok/block/contention.hpp>)
#include <ok/block/contention.hpp>
#endif
#include <cassert>
#include <cerrno>
#include <cstring>

#include <unistd.h>

extern "C"
{
#include "../../apps/disks/service.h"
#include "../../apps/setupd/layout.h"

    void ok_platform_console_write_char(char)
    {
    }
}

namespace
{
unsigned sleeps{}, drains{}, services{};
bool interrupts{true};
bool fail_sync{};
} // namespace

namespace ok
{
Result<u64> arch::monotonic_nanoseconds()
{
    return 42;
}

bool interrupt::platform_irqs_started()
{
    return interrupts;
}

bool interrupt::wait_for_event(EventSequence& event, usize sample, u64 deadline, IrqLine)
{
    assert(interrupts && deadline > 42 && deadline <= 1'000'042 && event.observe() == sample);
    // The first halt is refused, the next wakes on an interrupt.
    return ++sleeps % 2 == 0;
}

usize interrupt::drain_platform_irqs()
{
    assert(interrupts);
    ++drains;
    return 0;
}
} // namespace ok

namespace ok::fs
{
struct FatFileSystem
{
};

struct IsoFileSystem
{
};

struct Ext4FileSystem
{
};

struct VolumeProviders
{
    FatFileSystem* fat;
    IsoFileSystem* iso;
    Ext4FileSystem* ext4;
};

struct Options
{
    u32 uid, gid, mask;
};

Result<Node*> mount_volume(driver::BlockDevice&, VolumeProviders, bool, Options)
{
    struct Root final : os::boot::media::Fixed
    {
        std::string_view name() const override
        {
            return "/";
        }

        Metadata metadata() const override
        {
            return {};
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
            return fail_sync ? Status::io_error() : os::boot::media::partition.flush();
        }
    };

    static Root root;
    return &root;
}
} // namespace ok::fs

#include "../../modules/boot/media_provider.hpp"

namespace
{
using namespace os::boot;
using namespace os::boot::media;
enum class Op
{
    read,
    write,
    flush,
    check,
    reopen
};

struct Device final
    : driver::BlockDevice
    , os::drivers::Medium
{
    static constexpr usize size = 8 * 1024 * 1024;
    std::array<std::byte, size> data{};
    Op op{};
    u64 sector{};
    unsigned skip{}, refusals{}, attempts{}, writes{}, flushes{};
    Status outcome{};
    bool armed{}, removed{};

    void refuse(Op which, u64 at = 0, unsigned prior = 0, Status result = {})
    {
        assert(!armed);
        op = which;
        sector = at;
        skip = prior;
        refusals = 33;
        attempts = services = sleeps = drains = 0;
        outcome = result;
        armed = true;
    }

    Status admit(Op which, u64 at = 0)
    {
        if (removed)
        {
            return Status::no_device();
        }
        if (!armed || which != op || at != sector)
        {
            return {};
        }
        if (skip)
        {
            --skip;
            return {};
        }
        ++attempts;
        if (refusals)
        {
            return --refusals % 2 ? Status::would_block() : Status::busy();
        }
        armed = false;
        removed = outcome.code() == StatusCode::no_device;
        return outcome;
    }

    void served() const
    {
        assert(!armed && attempts == 34 && services >= 33);
        assert(interrupts ? sleeps >= 2 && drains >= 1 : !sleeps && !drains);
    }

    driver::BlockGeometry geometry() const override
    {
        return {size / 512, 512, true};
    }

    Status check() override
    {
        return admit(Op::check);
    }

    Status reopen() override
    {
        return admit(Op::reopen);
    }

    Status read_blocks(u64 first, std::span<std::byte> out) override
    {
        if (auto st = admit(Op::read, first); !st)
        {
            return st;
        }
        assert(first * 512 + out.size() <= size);
        std::memcpy(out.data(), data.data() + first * 512, out.size());
        return {};
    }

    Status write_blocks(u64 first, std::span<const std::byte> in) override
    {
        auto st = admit(Op::write, first);
        // A failed command may already have changed the disk.
        if (st || st.code() == StatusCode::io_error)
        {
            assert(first * 512 + in.size() <= size);
            ++writes;
            std::memcpy(data.data() + first * 512, in.data(), in.size());
        }
        return st;
    }

    Status flush() override
    {
        auto st = admit(Op::flush);
        if (st)
        {
            ++flushes;
        }
        return st;
    }
} disk;

Drive& drive = drives[0];

Status command(unsigned action)
{
    media_command cmd{drive.info.generation, 0, disk.size, action, 0, 1000, FS_EXT4};
    return drive.status.write(0, std::as_bytes(std::span{&cmd, 1}));
}

// Use the formatter and installer's real writes, readback and barriers.
Node* endpoint = &drive.bytes;

extern "C" ssize_t __wrap_pwrite(int, const void* data, size_t n, off_t at)
{
    if (auto st = endpoint->write(at, {static_cast<const std::byte*>(data), n}); !st)
    {
        errno = EIO;
        return -1;
    }
    return n;
}

extern "C" ssize_t __wrap_pread(int, void* data, size_t n, off_t at)
{
    auto result = endpoint->read(at, n);
    if (!result)
    {
        return -1;
    }
    std::memcpy(data, result.value().data.data(), result.value().size);
    return result.value().size;
}

extern "C" int __wrap_fsync(int)
{
    return endpoint->sync() ? 0 : -1;
}

int format(unsigned action)
{
    disk_row row{};
    row.bytes = disk.size;
    row.logical = 512;
    row.start = action == DISK_TABLE ? 0 : 1048576;
    row.length = action == DISK_TABLE ? disk.size : 4 * 1048576;
    int rc = disk_format(7, &row, action, 1000, 0);
    return rc == DISK_OK && !drive.bytes.sync() ? DISK_IO : rc;
}

void exercise(std::string_view scenario)
{
    assert(disks.append({&disk, "usb0", "usb", 512, "Test", true, &disk}));
    disks.selected = 1;
    drive.bytes.drive = drive.status.drive = &drive;
    drive.bytes.raw = drive.present = true;
    drive.introduce();
    smp::spin_service = []
    {
        assert(smp::cpu_mode(smp::current_cpu()) & smp::cpu_mode_spinning);
        ++services;
    };
#if __has_include(<ok/block/contention.hpp>)
    unsigned polls{};
    block::SlotHolder holder;
    holder.join([](void* count) { ++*static_cast<unsigned*>(count); }, &polls);
#endif
    disk.data[1080] = std::byte{0x53};
    disk.data[1081] = std::byte{0xef};
    std::array<std::byte, 512> page{};
    media_info info{};

    if (scenario == "inspect")
    {
        for (unsigned sector : {0, 2})
        {
            interrupts = sector != 0;
            disk.refuse(Op::read, sector);
            assert(inspect(disks.entries[0], info, false) && info.fs[0] == FS_EXT4);
            disk.served();
        }
    }
    else if (scenario == "mount")
    {
        disk.refuse(Op::read, 2, 1);
        assert(command(DISK_MOUNT) && mounted == 0);
        disk.served();
    }
    else if (scenario == "unmount")
    {
        assert(command(DISK_MOUNT));
        disk.refuse(Op::flush);
        assert(command(DISK_UNMOUNT) && mounted < 0 && disk.flushes == 1);
        disk.served();
    }
    else if (scenario == "gone")
    {
        assert(command(DISK_MOUNT));
        fail_sync = true;
        disk.refuse(Op::flush, 0, 0, Status::io_error());
        assert(command(DISK_UNMOUNT).code() == StatusCode::io_error && mounted == 0);
        disk.served();
        disk.refuse(Op::flush, 0, 0, Status::no_device());
        assert(command(DISK_UNMOUNT).code() == StatusCode::no_device && mounted < 0);
        disk.served();
    }
    else if (scenario == "flush")
    {
        assert(drive.bytes.write(0, page));
        disk.refuse(Op::flush);
        assert(drive.bytes.sync() && !drive.io.dirty() && disk.flushes == 1);
        disk.served();
        assert(drive.bytes.write(0, page));
        disk.refuse(Op::flush);
        drain(false);
        assert(failure && !drive.io.dirty());
        disk.served();
    }
    else if (scenario == "eject")
    {
        disk.refuse(Op::flush);
        assert(command(DISK_EJECT) && drive.ejected && !drive.present && drive.safe == drive.arrival);
        disk.served();
    }
    else if (scenario == "medium")
    {
        disk.refuse(Op::check);
        drive.refresh();
        disk.served();
        disk.refuse(Op::check, 0, 0, Status::io_error());
        assert(command(DISK_EJECT).code() == StatusCode::io_error && drive.present && !disk.flushes);
        disk.served();
        drive.info.sectors = 0;
        disk.refuse(Op::reopen);
        drive.refresh();
        assert(drive.valid());
        disk.served();
    }
    else if (scenario == "format")
    {
        disk.refuse(Op::write, 2048);
        assert(format(DISK_EXT4) == DISK_OK && !drive.io.dirty());
        disk.served();
        assert(disk.data[1048576 + 1080] == std::byte{0x53});
        disk.refuse(Op::flush);
        assert(format(DISK_EXT4) == DISK_OK && !drive.io.dirty());
        disk.served();
        disk.refuse(Op::read, 2);
        assert(format(DISK_TABLE) == DISK_OK && !drive.io.dirty());
        disk.served();
    }
    else if (scenario == "gpt")
    {
        assert(format(DISK_TABLE) == DISK_OK);
        for (unsigned sector : {1, 2, 2048, 2050, 2112})
        {
            disk.refuse(Op::read, sector);
            assert(inspect(disks.entries[0], info, false) && info.start[0] == 2048);
            disk.served();
        }
        // A bad sector in a partition leaves the table usable.
        for (unsigned sector : {2048, 2050, 2112})
        {
            disk.refuse(Op::read, sector, 0, Status::io_error());
            assert(inspect(disks.entries[0], info, false) && info.count == 1 && info.fs[0] == FS_UNKNOWN);
            disk.served();
            disk.refuse(Op::read, sector, 0, Status::no_device());
            assert(inspect(disks.entries[0], info, false).code() == StatusCode::no_device);
            disk.served();
            disk.removed = false;
        }
    }
    else if (scenario == "install")
    {
        std::memcpy(disk.data.data(), SETUP_LIVE, sizeof(SETUP_LIVE));
        disk.data[1024 + 92] = std::byte{4};
        std::array<std::byte, 1024> super{};
        disk.refuse(Op::read, 2);
        assert(setup::select(super));
        disk.served();
        setup_disk candidate{};
        disk.refuse(Op::read, 0);
        assert(setup::describe(disks.entries[0], false, candidate) && candidate.writable);
        disk.served();
        RawDiskFileSystem target;
        assert(target.attach(disk));
        auto file = target.root().lookup_child_retained("vda");
        assert(file);
        std::array<std::byte, 6000> data{};
        disk.refuse(Op::read, 11);
        assert(file.value()->write(1, data) && disk.writes == 2);
        disk.served();
        disk.refuse(Op::flush);
        assert(target.drain() && !target.dirty());
        disk.served();
        endpoint = file.value();
        uint8_t marker[512] = SETUP_PENDING;
        for (auto op : {Op::write, Op::flush, Op::read})
        {
            disk.refuse(op, op == Op::flush ? 0 : 12);
            const auto before = disk.writes;
            assert(!setup_replace(7, marker, sizeof(marker), 12 * 512) && disk.writes == before + 1);
            disk.served();
        }
        assert(file.value()->release());
    }
    else if (scenario == "remove")
    {
        disk.refuse(Op::flush, 0, 0, Status::no_device());
        assert(command(DISK_EJECT).code() == StatusCode::no_device && drive.present && !drive.ejected);
        disk.served();
    }
    else if (scenario == "error")
    {
        disk.refuse(Op::read, 2, 1, Status::io_error());
        assert(command(DISK_MOUNT).code() == StatusCode::io_error && mounted < 0);
        disk.served();
        disk.refuse(Op::read, 2, 0, Status::no_device());
        assert(inspect(disks.entries[0], info, false).code() == StatusCode::no_device && !info.count);
        disk.served();
    }
    else if (scenario == "write")
    {
        disk.refuse(Op::write, 10, 0, Status::io_error());
        std::array<std::byte, 6000> data{};
        assert(drive.bytes.write(1, data).code() == StatusCode::io_error && drive.io.dirty());
        disk.served();
        assert(disk.writes == 2 && drive.info.generation == 2);
    }
    else
    {
        assert(false);
    }
#if __has_include(<ok/block/contention.hpp>)
    assert(polls && !block::contention.waiters.load());
#endif
}
} // namespace

extern "C" int main(int argc, char** argv)
{
    assert(argc == 2);
    exercise(argv[1]);
    return 0;
}
