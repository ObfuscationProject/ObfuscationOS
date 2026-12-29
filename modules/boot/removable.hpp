#pragma once
#include <ok/fs/vfs.hpp>
#include <ok/smp/gate.hpp>
#include <ok/smp/smp.hpp>
#include "disk_facts.hpp"
#include "recovery_transfer.hpp"

extern "C" void ok_platform_console_write_char(char);

namespace os::boot::media
{
using namespace ok::fs;

// A borrowed VFS attachment cannot be retired. Keep the directory and its
// identities permanent, and switch the provider only with no retained paths.
inline std::atomic_flag changing{};

struct Hold
{
    bool held{!changing.test_and_set()};

    ~Hold()
    {
        if (held)
        {
            changing.clear();
        }
    }
};

inline int mounted = -1;
inline smp::SpinLock identities{};
inline unsigned references{};

inline bool retained()
{
    smp::ScopedSpinLock guard(identities);
    return references != 0;
}

inline Node* volume{};
inline u32 owner{};
inline bool readonly{};
inline constinit Partition partition{};
inline Node* directory{};

inline void attributes(Metadata& m, u64 inode)
{
    auto& a = m.attributes;
    a.inode = inode;
    a.mark(Attribute::inode);
    a.mark(Attribute::blocks512);
    for (auto* t : {&a.access, &a.modification, &a.change})
    {
        *t = {.source = TimestampSource::kernel_fixed};
    }
    a.mark(Attribute::access_time);
    a.mark(Attribute::modification_time);
    a.mark(Attribute::change_time);
}

class Fixed : public Node
{
public:
    const void* filesystem_identity() const override
    {
        return directory;
    }

    Status chmod(u32) override
    {
        return Status::permission();
    }

    Status chown(u32, u32) override
    {
        return Status::permission();
    }

    Status create(std::string_view, NodeType) override
    {
        return Status::permission();
    }

    Node* lookup(std::string_view) override
    {
        return nullptr;
    }
};

class View final : public Fixed
{
public:
    Node* node{};
    static Result<Node*> wrap(Result<Node*> retained);

    std::string_view name() const override
    {
        return node == volume ? disks.entries[mounted].name : node->name();
    }

    static Metadata visible(Metadata m)
    {
        m.uid = m.gid = owner;
        m.mode =
            mode_for(m.type, m.mode & (m.type == NodeType::directory ? 0700u : 0600u) & (readonly ? 0500u : 0700u));
        attributes(m, m.attributes.inode + 256);
        return m;
    }

    Metadata metadata() const override
    {
        return visible(node->metadata());
    }

    Result<Metadata> query_metadata() const override
    {
        auto result = node->query_metadata();
        if (!result)
        {
            return result.status();
        }
        return visible(result.value());
    }

    Status retain() override
    {
        auto st = node->retain();
        if (st)
        {
            smp::ScopedSpinLock guard(identities);
            ++references;
        }
        return st;
    }

    Status release() override
    {
        auto st = node->release();
        smp::ScopedSpinLock guard(identities);
        --references;
        return st;
    }

    Result<Node*> lookup_child_retained(std::string_view child) override
    {
        if (child == ".." && node == volume)
        {
            return directory;
        }
        return wrap(node->lookup_child_retained(child));
    }

    Result<PathString> directory_path(const Node& root) const override
    {
        if (&root != directory)
        {
            return Status::not_found();
        }
        auto path = node->directory_path(*volume);
        if (!path)
        {
            return path.status();
        }
        PathString out;
        if (!out.assign("/") || !out.append(disks.entries[mounted].name) || !out.append(path.value().view()))
        {
            return Status::no_space();
        }
        return out;
    }

    Result<DirectoryListing> list_from(usize start, DirectoryReadIntent intent) const override
    {
        auto result = node->list_from(start, intent);
        if (result)
        {
            for (usize i = 0; i < result.value().count; ++i)
            {
                auto& m = result.value().entries[i].metadata;
                m = visible(m);
            }
        }
        return result;
    }

    Result<DirectoryListing> list(DirectoryReadIntent intent) const override
    {
        return list_from(0, intent);
    }

    Result<FileBuffer> read(usize at, usize size) const override
    {
        return node->read(at, size);
    }

    Status write(usize at, std::span<const std::byte> data) override
    {
        return readonly ? Status::denied() : node->write(at, data);
    }

    Status truncate(usize size) override
    {
        return readonly ? Status::denied() : node->truncate(size);
    }

    Status sync() override
    {
        return node->sync();
    }

    Result<FilesystemStatistics> filesystem_statistics() const override
    {
        return node->filesystem_statistics();
    }

    Result<Node*> create_child_retained(std::string_view name, const InitialNodeAttributes& a) override
    {
        if (readonly || (a.type != NodeType::regular && a.type != NodeType::directory))
        {
            return Status::denied();
        }
        auto attributes = a;
        if (fat)
        {
            const auto parent = node->metadata();
            attributes.uid = parent.uid;
            attributes.gid = parent.gid;
            attributes.mode = parent.mode & (a.type == NodeType::directory ? 0777u : 0666u);
        }
        return wrap(node->create_child_retained(name, attributes));
    }

    static inline bool fat{};
};

inline constinit View views[256]{};

inline Result<Node*> View::wrap(Result<Node*> retained)
{
    if (!retained)
    {
        return retained.status();
    }
    Node* raw = retained.value();
    const auto type = raw->metadata().type;
    if (type == NodeType::regular || type == NodeType::directory)
    {
        smp::ScopedSpinLock guard(identities);
        for (auto& view : views)
        {
            if (!view.node || view.node == raw)
            {
                if (!view.node)
                {
                    view.node = raw;
                }
                ++references;
                return &view;
            }
        }
    }
    (void)raw->release();
    return Status::unsupported("removable file kind or identity limit");
}

inline Metadata fixed(NodeType type, u32 mode, usize size, usize inode)
{
    Metadata m{
        .type = type,
        .size = size,
        .mode = mode_for(type, mode),
        .uid = 0,
        .gid = 0,
        .link_count = 1,
        .block_size = 512,
        .blocks = blocks_for_size(size)
    };
    attributes(m, inode);
    return m;
}

class Directory final : public Fixed
{
public:
    std::string_view name() const override
    {
        return "/";
    }

    Metadata metadata() const override
    {
        return fixed(NodeType::directory, 0755, 0, 1);
    }

    Result<FileBuffer> read(usize, usize) const override
    {
        return Status::is_directory();
    }

    Status write(usize, std::span<const std::byte>) override
    {
        return Status::is_directory();
    }

    Result<PathString> directory_path(const Node& root) const override
    {
        if (&root != this)
        {
            return Status::not_found();
        }
        return PathString{};
    }

    Result<Node*> lookup_child_retained(std::string_view child) override;

    Result<DirectoryListing> list(DirectoryReadIntent) const override
    {
        Hold lock;
        if (!lock.held)
        {
            return Status::busy();
        }
        Result<DirectoryListing> result{std::in_place};
        if (mounted >= 0)
        {
            auto& entry = result.value().entries[0];
            if (auto st = entry.name.assign(disks.entries[mounted].name); !st)
            {
                return st;
            }
            entry.metadata = View::visible(volume->metadata());
            result.value().count = 1;
        }
        return result;
    }
};

inline constinit Directory root{};
inline Status open_volume(const media_command& cmd);

struct Drive;

class Endpoint final : public Fixed
{
public:
    Drive* drive{};
    bool raw{};
    char file[12]{};

    std::string_view name() const override
    {
        return file;
    }

    Metadata metadata() const override;
    Result<FileBuffer> read(usize at, usize size) const override;
    Status write(usize at, std::span<const std::byte> data) override;
    Status sync() override;
    Status retain() override;
    Status release() override;
};

struct Drive
{
    unsigned slot{};
    bool present{};
    std::atomic<unsigned> writers{}; // Users of the raw file.
    media_info info{};
    Endpoint status{}, bytes{};
    raw::Transfer<smp::ServingGate<smp::LockRank::fs_provider>, Status> io{};

    driver::BlockDevice& device() const
    {
        return *disks.entries[slot].device;
    }

    bool allowed() const
    {
        const auto& disk = disks.entries[slot];
        return present && slot != disks.selected && disk.removable && disk.device != disks.root;
    }

    bool valid() const
    {
        const auto g = device().geometry();
        return allowed() && g.block_count && g.block_count == info.sectors && g.block_size == 512;
    }

    void introduce()
    {
        const auto generation = info.generation;
        describe(disks.entries[slot], info, false);
        info.flags |= DISK_REMOVABLE | DISK_HAS_EXFAT;
#if !__has_include(<ok/fs/volume.hpp>)
        info.flags |= DISK_LEGACY;
#endif
        info.generation = generation + 1;
    }

    // A reader keeps its name while cards change. The card that is there now is
    // opened only when nothing can still write what was meant for the last one:
    // no volume is mounted and nobody has the raw file.
    void refresh()
    {
        auto* medium = disks.entries[slot].medium;
        if (!medium || !allowed() || mounted == (int)slot || writers.load() || medium->check())
        {
            return;
        }
        if (io.dirty())
        {
            lose();
        }
        const auto status = medium->reopen();
        const auto g = device().geometry();
        if (status && g.block_size == 512 && raw::fits<usize>(g.block_count))
        {
            introduce();
        }
        else if (info.sectors)
        {
            info.sectors = 0;
            ++info.generation;
        }
    }

    void lose()
    {
        for (auto part : {std::string_view("OK_MEDIA_LOST disk="), disks.entries[slot].name, std::string_view("\n")})
        {
            for (char c : part)
            {
                ok_platform_console_write_char(c);
            }
        }
        io.forget();
    }

    // Ask only after a failure: a disk that is still there keeps its error.
    bool gone() const
    {
        return device().flush().code() == StatusCode::no_device;
    }

    void release_volume()
    {
        for (auto& view : views)
        {
            view.node = nullptr;
        }
        mounted = -1;
        volume = nullptr;
        info.owner = info.mounted = 0;
        info.flags &= ~DISK_IN_USE;
        ++info.generation;
    }

    Status command(const media_command& cmd)
    {
        if (!valid() || cmd.generation != info.generation || cmd.uid < 1000)
        {
            return Status::denied();
        }
        if (cmd.action == DISK_UNMOUNT)
        {
            if (mounted != (int)slot || info.mounted != cmd.part || owner != cmd.uid || retained())
            {
                return Status::busy();
            }
            const auto st = volume->sync();
            const bool lost = !st && gone();
            if (!st && !lost)
            {
                return st;
            }
            release_volume();
            if (lost)
            {
                lose();
            }
            return lost ? Status::no_device("disk gone before its unmount") : Status{};
        }
        if (mounted == (int)slot)
        {
            return Status::busy();
        }
        const auto expected = info.generation;
        refresh();
        if (info.generation != expected || !valid())
        {
            return Status::no_device();
        }
        if (auto st = io.flush([&] { return device().flush(); }, true); !st)
        {
            return st;
        }
        if (cmd.action == DISK_EJECT)
        {
            if (device().geometry().writable)
            {
                if (auto st = device().flush(); !st)
                {
                    return st;
                }
            }
            present = false;
            return {};
        }
        if (cmd.action != DISK_MOUNT || mounted >= 0)
        {
            return Status::busy();
        }
        media_info current{};
        if (auto st = inspect(disks.entries[slot], current, false); !st)
        {
            return st;
        }
        for (unsigned i = 0; i < current.count; i++)
        {
            if (cmd.part == current.number[i] && cmd.start == current.start[i] * 512
                && cmd.length == current.length[i] * 512 && cmd.fs == current.fs[i] && cmd.fs != FS_UNKNOWN)
            {
                partition.bind(device(), {current.start[i], current.length[i], cmd.part, 1});
                readonly = !device().geometry().writable || current.readonly[i];
                if (auto st = open_volume(cmd); !st)
                {
                    return st;
                }
                current.flags = info.flags | DISK_IN_USE;
                current.generation = info.generation + 1;
                current.owner = cmd.uid;
                current.mounted = cmd.part;
                mounted = (int)slot;
                info = current;
                return {};
            }
        }
        return Status::denied();
    }
};

inline constinit Drive drives[DISK_MAX]{};

inline Metadata Endpoint::metadata() const
{
    return fixed(
        NodeType::regular,
        0600,
        raw ? static_cast<usize>(drive->info.sectors * 512) : sizeof(media_info),
        2 + drive->slot * 2 + raw
    );
}

inline Result<FileBuffer> Endpoint::read(usize at, usize size) const
{
    Hold lock;
    if (!lock.held)
    {
        return Status::busy();
    }
    if (!raw && !at)
    {
        drive->refresh();
    }
    if (raw ? !drive->valid() : !drive->allowed())
    {
        return Status::no_device();
    }
    Result<FileBuffer> result{std::in_place};
    auto& bytes = result.value();
    usize length = metadata().size;
    if (at >= length || !size)
    {
        return result;
    }
    if (size > length - at)
    {
        size = length - at;
    }
    if (size > bytes.data.size())
    {
        size = bytes.data.size();
    }
    bytes.size = size;
    if (raw)
    {
        if (mounted == (int)drive->slot)
        {
            return Status::busy();
        }
        if (auto st = drive->io.read(drive->device(), at, std::span(bytes.data).first(size)); !st)
        {
            return st;
        }
    }
    else
    {
        drive->info.errors = drive->device().io_stats().errors;
        __builtin_memcpy(bytes.data.data(), reinterpret_cast<const char*>(&drive->info) + at, size);
    }
    return result;
}

inline Status Endpoint::write(usize at, std::span<const std::byte> data)
{
    Hold lock;
    if (!lock.held)
    {
        return Status::busy();
    }
    if (!drive->valid())
    {
        return Status::no_device();
    }
    if (!raw)
    {
        if (at || data.size() != sizeof(media_command))
        {
            return Status::invalid_argument();
        }
        media_command cmd;
        __builtin_memcpy(&cmd, data.data(), sizeof(cmd));
        return drive->command(cmd);
    }
    if (mounted == (int)drive->slot)
    {
        return Status::busy();
    }
    if (!drive->device().geometry().writable || at > metadata().size || data.size() > metadata().size - at)
    {
        return Status::denied();
    }
    ++drive->info.generation;
    return drive->io.write(drive->device(), at, data);
}

inline Status Endpoint::retain()
{
    drive->writers.fetch_add(raw);
    return {};
}

inline Status Endpoint::release()
{
    drive->writers.fetch_sub(raw);
    return {};
}

inline Status Endpoint::sync()
{
    Hold lock;
    if (!lock.held || mounted == (int)drive->slot)
    {
        return Status::busy();
    }
    if (!drive->valid())
    {
        return Status::no_device();
    }
    return drive->io.flush([&] { return drive->device().flush(); }, true);
}

inline Result<Node*> Directory::lookup_child_retained(std::string_view child)
{
    Hold lock;
    if (!lock.held)
    {
        return Status::busy();
    }
    if (child == "." || child == "..")
    {
        return this;
    }
    if (mounted >= 0 && child == disks.entries[mounted].name)
    {
        if (auto st = volume->retain(); !st)
        {
            return st;
        }
        return View::wrap(volume);
    }
    for (auto& drive : drives)
    {
        for (auto* file : {&drive.status, &drive.bytes})
        {
            if (drive.present && child == file->name())
            {
                (void)file->retain();
                return file;
            }
        }
    }
    return Status::not_found();
}

inline bool available()
{
    for (unsigned i = 0; i < disks.count; i++)
    {
        if (disks.entries[i].removable && i != disks.selected)
        {
            return true;
        }
    }
    return false;
}

inline void attach(VirtualFileSystem& vfs)
{
    directory = &root;
    if (!vfs.mount("/media", root))
    {
        return;
    }
    for (unsigned i = 0; i < disks.count; i++)
    {
        const auto& disk = disks.entries[i];
        const auto sectors = disk.device->geometry().block_count;
        if (!disk.removable || i == disks.selected || disk.device == disks.root
            || (!raw::fits<usize>(sectors) && (sectors || !disk.medium)))
        {
            continue;
        }
        auto& drive = drives[i];
        drive.slot = i;
        drive.present = true;
        drive.introduce();
        drive.status.drive = drive.bytes.drive = &drive;
        drive.bytes.raw = true;
        __builtin_memcpy(drive.bytes.file, ".raw00", 7);
        __builtin_memcpy(drive.status.file, ".info00", 8);
        media_path(drive.bytes.file, i);
        media_path(drive.status.file, i);
        char path[] = "/run/removable00";
        media_path(path, i);
        (void)vfs.create({}, path, NodeType::regular, 0600, 0, 0);
    }
}

// The first failure of a disk that is still there. It belongs to the verdict of
// the shutdown, which seals the root all the same.
inline constinit Status failure{};

inline void fail(Status status)
{
    if (failure)
    {
        failure = status;
    }
}

inline void drain(bool seal)
{
    Hold lock;
    if (!lock.held)
    {
        return fail(Status::busy("removable disk in use at shutdown"));
    }
    // Non-root USB devices can already be retired at the seal.
    if (volume && !seal)
    {
        if (auto st = volume->sync(); !st)
        {
            auto& drive = drives[mounted];
            drive.gone() ? drive.lose() : fail(st);
        }
    }
    for (auto& drive : drives)
    {
        if (!drive.io.dirty())
        {
            continue;
        }
        if (seal)
        {
            fail(Status::busy("removable disk write after preflight"));
        }
        else if (auto st = drive.io.flush([&] { return drive.device().flush(); }, true); !st)
        {
            drive.gone() ? drive.lose() : fail(st);
        }
    }
}
} // namespace os::boot::media
