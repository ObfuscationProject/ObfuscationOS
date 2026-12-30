#include <ok/arch/clock.hpp>
#include <ok/arch/realtime.hpp>
#include <ok/arch/terminal_power.hpp>
#include <ok/core/shutdown_storage.hpp>
#include <ok/fs/devfs.hpp>
#include <ok/fs/ext4/layout.hpp>
#include <ok/fs/ext4_mounted_common_profile.hpp>
#include <ok/fs/fat_fs.hpp>
#include <ok/fs/procfs.hpp>
#include <ok/fs/sysfs.hpp>
#include "../../apps/setupd/media.h"
#include "disk_facts.hpp"
#include "distribution.hpp"
#include "driver_modules.hpp"
#include "partitions.hpp"
#if !defined(OS_RECOVERY_TARGET) && !defined(OS_SETUP_TARGET)
#include "media_provider.hpp"
#endif
#ifdef OS_SETUP_TARGET
#include "setup.hpp"
#endif

#include <new>
#include <optional>
#ifdef OS_RECOVERY_TARGET
#include "recovery_disk.hpp"
#endif

#ifdef OS_NET_DHCP
#include "network_policy.hpp"
#endif

extern "C" void ok_platform_console_write_char(char);

namespace
{
using os::boot::disks;
using Super = std::array<std::byte, 1024>;
alignas(os::boot::Partition) std::byte partition_storage[sizeof(os::boot::Partition)];
ok::u32 partition_number{};
#ifdef OS_RECOVERY_TARGET
bool raw_candidates[disks.entries.size()]{};
constinit os::boot::RawDiskFileSystem more_raw[disks.entries.size() - 1];
#endif

void report(std::string_view value)
{
    for (char c : value)
    {
        ok_platform_console_write_char(c);
    }
}

void report_source()
{
    report("OK_STORAGE scope=hardware source=");
    report(disks.entries[disks.selected].source);
}

ok::Status select_root(Super& super, bool& fat)
{
#ifdef OS_SETUP_TARGET
    fat = false;
    return os::boot::setup::select(super);
#endif
    const auto ext4 = [&] { return super[56] == std::byte{0x53} && super[57] == std::byte{0xef}; };
    ok::usize fallback = disks.count;
    fat = false;
    partition_number = 0;
#ifdef OS_RECOVERY_TARGET
    for (auto& eligible : raw_candidates)
    {
        eligible = false;
    }
#endif
    auto failure = ok::Status::not_found("no readable disk");
    for (ok::usize i = 0; i < disks.count; ++i)
    {
        const auto& disk = disks.entries[i];
        if (!disk.device->geometry().writable)
        {
            continue;
        }
        const os::boot::raw::Device device{*disk.device};
        std::array<std::byte, 512> boot{};
        if (auto status = device.read_blocks(0, boot); !status)
        {
            failure = status;
            continue;
        }
        if (!__builtin_memcmp(boot.data(), SETUP_PENDING, sizeof(SETUP_PENDING)))
        {
            report("OK_SETUP unfinished disk=");
            report(disk.name);
            report("\n");
            continue;
        }
        if (auto status = device.read_blocks(2, super); !status)
        {
            failure = status;
            continue;
        }
        if (ext4())
        {
            disks.selected = i;
            disks.root = disk.device;
            return {};
        }
        os::boot::Partitions table;
        if (auto status = table.read(disk, boot); status)
        {
            os::boot::Extent selected{};
            bool installed = false;
            ok::u64 newest = 0;
            for (ok::usize j = 0; j < table.count; ++j)
            {
                const auto& extent = table.entries[j];
                if (!extent.usable || extent.sectors < 4)
                {
                    continue;
                }
                if (!device.read_blocks(extent.first, boot)
                    || !__builtin_memcmp(boot.data(), SETUP_PENDING, sizeof(SETUP_PENDING)))
                {
                    continue;
                }
                if (auto read = device.read_blocks(extent.first + 2, super); !read)
                {
                    failure = read;
                    continue;
                }
                if (ext4())
                {
                    if (!__builtin_memcmp(boot.data(), SETUP_SYSTEM, sizeof(SETUP_SYSTEM)))
                    {
                        ok::u64 order = 0;
                        if (device.read_blocks(extent.first + 1, boot)
                            && !__builtin_memcmp(boot.data(), SETUP_ORDER, 8))
                        {
                            order = disk_le64(reinterpret_cast<const uint8_t*>(boot.data()) + 8);
                        }
                        if (!installed || order > newest)
                        {
                            selected = extent;
                            newest = order;
                            installed = true;
                        }
                        continue;
                    }
                    if (!selected.number)
                    {
                        selected = extent;
                    }
                }
            }
            if (selected.number)
            {
                auto* partition = new (partition_storage) os::boot::Partition{};
                partition->bind(*disk.device, selected);
                disks.selected = i;
                disks.root = partition;
                partition_number = selected.number;
                return partition->read_blocks(2, super);
            }
            if (table.count && !device.read_blocks(0, boot))
            {
                continue;
            }
        }
        else
        {
            failure = status;
        }
        ok::fs::FatVolume candidate;
        const auto probe = candidate.mount(*disk.device);
        if (!probe && probe.code() == ok::StatusCode::io_error)
        {
            failure = probe;
            continue;
        }
        if (probe || !__builtin_memcmp(boot.data() + 3, "EXFAT   ", 8)
            || !__builtin_memcmp(boot.data() + 82, "FAT32   ", 8))
        {
            if (!fat)
            {
                fallback = i;
                fat = true;
            }
        }
        else if (!table.partitioned)
        {
#ifdef OS_RECOVERY_TARGET
            raw_candidates[i] = os::boot::raw::fits<ok::usize>(disk.device->geometry().block_count);
            if (!raw_candidates[i])
            {
                continue;
            }
#endif
            if (fallback == disks.count)
            {
                fallback = i;
            }
        }
    }
    if (fallback == disks.count)
    {
        return failure;
    }
    disks.selected = fallback;
    disks.root = disks.entries[fallback].device;
    super = {};
    return {};
}

void report_unsigned(ok::usize value)
{
    char digits[20]{};
    ok::usize length = 0;
    do
    {
        digits[length++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value && length < sizeof(digits));
    while (length)
    {
        ok_platform_console_write_char(digits[--length]);
    }
}

ok::fs::Ext4FileSystem root_filesystem;
ok::fs::DeviceFileSystem device_filesystem;
ok::fs::CpuSysFileSystem cpu_filesystem;
ok::fs::FatFileSystem media_filesystem;
using JournalRoot = ok::fs::Ext4MountedMetadata<1>;
JournalRoot::Registry journal_registry;
alignas(JournalRoot::CommonStorage) std::array<std::byte, sizeof(JournalRoot::CommonStorage)> journal_common_storage{};
alignas(JournalRoot) std::array<std::byte, sizeof(JournalRoot)> journal_storage{};
bool journal_constructed{};
ok::fs::VfsMountHandle journal_attachment{};
ok::fs::VfsMountHandle run_attachment{};
ok::fs::VirtualFileSystem* journal_vfs{};
ok::driver::BlockDevice* journal_device{};
ok::driver::BlockGeometry journal_geometry{};
std::optional<JournalRoot::Registry::Registration> journal_registration;
bool journal_boot_complete{};
bool journal_borrowed_children{};
// The durable root and its device, for the clean seal. The root stays a
// borrowed mount: the kernel's /dev beneath it is borrowed too, so the root
// cannot be detached; the seal freezes it in place (later writes fail).
bool durable_root{};
ok::fs::VirtualFileSystem* durable_vfs{};
ok::driver::BlockDevice* durable_device{};
ok::driver::BlockGeometry durable_geometry{};
bool durable_boot_complete{};
#ifdef OS_RECOVERY_TARGET
// Only recovery may expose raw files. Halt drains every dirty target.
constinit os::boot::RawDiskFileSystem raw_disk;
ok::fs::VirtualFileSystem* raw_disk_vfs{};
bool raw_disk_published{};
#endif
enum class StorageShutdownPhase : ok::u8
{
    idle,
    detaching_run,
    detaching_root,
    freezing,
    resetting,
    sealed,
    failed
};
StorageShutdownPhase storage_shutdown_phase{StorageShutdownPhase::idle};
ok::ShutdownTicket storage_shutdown_ticket{};
ok::Status storage_shutdown_failure{};

JournalRoot& original_journal_root()
{
    return *std::launder(reinterpret_cast<JournalRoot*>(journal_storage.data()));
}

// The retained storage inventory, when it owns exactly this device.
os::drivers::BlockDriver* driver_for(const ok::driver::BlockDevice* device)
{
    auto* driver = os::boot::block_driver();
    return driver != nullptr && device == &driver->device() ? driver : nullptr;
}

ok::Status storage_shutdown_fail(ok::Status status)
{
    if (storage_shutdown_failure)
    {
        storage_shutdown_failure = status;
    }
    storage_shutdown_phase = StorageShutdownPhase::failed;
    return storage_shutdown_failure;
}

ok::Status admit_shutdown_action(ok::SystemPowerAction action)
{
    if (action != ok::SystemPowerAction::halt && action != ok::SystemPowerAction::reboot
        && action != ok::SystemPowerAction::poweroff)
    {
        return ok::Status::invalid_argument("storage shutdown action is invalid");
    }
    if (!ok::arch::terminal_power_action_supported(action))
    {
        return ok::Status::unsupported("storage shutdown action has no selected terminal backend");
    }
    // Selected preflight is non-consuming and repeatable before owner detachment.
    return ok::arch::preflight_terminal_power_action(action);
}

bool qualified_geometry(const ok::driver::BlockGeometry& geometry)
{
    return geometry.writable && geometry.block_size == 512 && geometry.block_count;
}

ok::Status admit_durable_shutdown(ok::fs::VirtualFileSystem& vfs, bool final)
{
    if (!durable_boot_complete || durable_vfs != &vfs || !durable_device || !run_attachment.valid()
        || !qualified_geometry(durable_geometry) || vfs.mode() != ok::fs::FileSystemMode::ext4_read_write)
    {
        return ok::Status::unsupported("clean shutdown requires the durable root and runtime mount");
    }
    // The boot snapshot identifies the writer. Its live report waits on the filesystem gate.
    if (final)
    {
        const auto state = root_filesystem.durable_report();
        if (state.profile != ok::fs::Ext4WriterProfile::durable || state.frozen)
        {
            return ok::Status::unsupported("durable root is not open for a clean seal");
        }
        const auto geometry = durable_device->geometry();
        if (!geometry.writable || geometry.block_size != 512 || geometry.block_count != durable_geometry.block_count)
        {
            return ok::Status::unsupported("durable root block geometry changed");
        }
    }
    auto* driver = driver_for(durable_device);
    if (driver == nullptr)
    {
        return ok::Status::unsupported("durable root block device is not the published module device");
    }
#ifdef OS_SETUP_TARGET
    if (final)
    {
        os::boot::setup::drain(storage_shutdown_phase != StorageShutdownPhase::idle);
    }
#endif
#if !defined(OS_RECOVERY_TARGET) && !defined(OS_SETUP_TARGET)
    if (final)
    {
        os::boot::media::drain(storage_shutdown_phase != StorageShutdownPhase::idle);
    }
#endif
    return final ? driver->preflight_shutdown() : driver->shutdown_capability();
}

ok::Status journal_owner(ok::fs::VirtualFileSystem& vfs)
{
    if (journal_borrowed_children)
    {
        return ok::Status::unsupported("borrowed children prevent journalled root detachment");
    }
    if (!journal_constructed || !journal_registration || !qualified_geometry(journal_geometry) || !journal_boot_complete
        || journal_vfs != &vfs || !journal_device || !journal_attachment.valid() || !run_attachment.valid()
        || vfs.mode() != ok::fs::FileSystemMode::ext4_journaled)
    {
        return ok::Status::unsupported("clean shutdown requires the original owned journalled root and runtime mount");
    }
    if (original_journal_root().policy() != ok::fs::Ext4MountedPolicy::ordered_data_dirty_noatime)
    {
        return ok::Status::unsupported("journalled root policy is not qualified");
    }
    return {};
}

#ifdef OS_RECOVERY_TARGET
os::drivers::BlockDriver* raw_owner(ok::fs::VirtualFileSystem& vfs)
{
    return raw_disk_vfs == &vfs && run_attachment.valid() && raw_disk.device() && raw_disk.sectors()
               ? driver_for(raw_disk.device())
               : nullptr;
}
#endif

ok::Status admit_shutdown_storage(ok::fs::VirtualFileSystem& vfs, ok::SystemPowerAction action)
{
    if (auto status = admit_shutdown_action(action); !status)
    {
        return status;
    }
    if (durable_root)
    {
        return admit_durable_shutdown(vfs, true);
    }
#ifdef OS_RECOVERY_TARGET
    if (raw_disk_published)
    {
        auto* driver = raw_owner(vfs);
        if (driver == nullptr)
        {
            return ok::Status::unsupported("raw recovery disk is not the published module device");
        }
        // One dead disk must not keep the others from their flush.
        ok::Status flushed{};
        for (auto* volume = &raw_disk; volume; volume = volume->next)
        {
            // Only the drained preflight can wait for a flush.
            if (storage_shutdown_phase == StorageShutdownPhase::idle)
            {
                if (auto status = volume->drain(); !status && flushed)
                {
                    flushed = status;
                }
            }
            const auto geometry = volume->device()->geometry();
            if (!volume->lost && (!qualified_geometry(geometry) || geometry.block_count != volume->sectors())
                && flushed)
            {
                flushed = ok::Status::unsupported("raw recovery disk geometry changed");
            }
        }
        return flushed ? driver->preflight_shutdown() : flushed;
    }
#endif
    if (auto status = journal_owner(vfs); !status)
    {
        return status;
    }
    const std::array<ok::fs::OwnedMountExpectation, 2> expected{
        {{journal_attachment, "/", ok::fs::OwnedMountKind::provider, {}},
         {run_attachment, "/run", ok::fs::OwnedMountKind::ram, journal_attachment}}
    };
    if (auto status = vfs.preflight_owned_mounts(expected); !status)
    {
        return status;
    }
    const auto& filesystem = original_journal_root();
    const auto state = filesystem.report();
    if (state.phase != ok::fs::Ext4MountPhase::readable || !state.status || !state.published || !state.epoch)
    {
        return ok::Status::unsupported("original journalled provider is not qualified for clean freeze");
    }
    if (state.reading)
    {
        return ok::Status::busy("original journalled provider has an active reader");
    }
    auto session = journal_registry.inspect(*journal_registration);
    if (!session)
    {
        return session.status();
    }
    const auto& owner = session.value();
    const auto buffers = filesystem.buffers();
    if (owner.state != ok::block::DeviceState::owned || owner.first_error != ok::StatusCode::ok
        || buffers.state != ok::fs::MetadataOwnerState::ready || buffers.first_error != ok::StatusCode::ok
        || owner.identity != buffers.device_identity || owner.registration_generation != buffers.registration_generation
        || owner.session_serial != buffers.session_serial || buffers.first_sector
        || buffers.sectors != journal_geometry.block_count)
    {
        return ok::Status::unsupported("original journalled block owner identity differs");
    }
    if (owner.in_flight || owner.pending_writes || buffers.read_pins || buffers.in_flight || buffers.transaction_active)
    {
        return ok::Status::busy("original journalled block owner has active or unflushed work");
    }
    auto* const device = journal_device;
    auto* driver = driver_for(device);
    if (!device || !driver)
    {
        return ok::Status::unsupported("journalled block device is not the published module device");
    }
    const auto geometry = device->geometry();
    if (!geometry.writable || geometry.block_size != 512 || geometry.block_count != journal_geometry.block_count
        || geometry.block_size != journal_geometry.block_size || geometry.writable != journal_geometry.writable)
    {
        return ok::Status::unsupported("original journalled block geometry changed");
    }
    return driver->preflight_shutdown();
}

// A root-owned 0755 directory at `path` (/run, /sys, /proc), created when the image
// lacks it; never a symlink.
ok::Status ensure_runtime_mountpoint(
    ok::fs::VirtualFileSystem& vfs,
    const ok::fs::ResolveContext& context,
    std::string_view path
)
{
    auto validate = [](const ok::fs::Metadata& metadata, bool created) -> ok::Status
    {
        if (metadata.type == ok::fs::NodeType::symlink)
        {
            return ok::Status::too_many_symlinks("runtime mount point must not be a symlink");
        }
        if (metadata.type != ok::fs::NodeType::directory)
        {
            return ok::Status::not_directory("runtime mount point is not a directory");
        }
        if (!metadata.link_count)
        {
            return ok::Status::not_found("runtime mount point was removed");
        }
        if (created
            && (metadata.uid != 0 || metadata.gid != 0 || (metadata.mode & ok::fs::mode_permission_mask) != 0755))
        {
            return ok::Status::denied("new runtime mount point has unexpected initial attributes");
        }
        return {};
    };
    // Inspect the direct final component without following a disk symlink.
    // The checked stat consumes its path reference before returning metadata.
    auto existing = vfs.try_stat_absolute(path, context.credentials, ok::fs::FinalComponent::no_follow);
    if (existing.result)
    {
        return validate(existing.result.value(), false);
    }
    if (existing.result.status().code() != ok::StatusCode::not_found)
    {
        return existing.result.status();
    }
    if (auto status = vfs.create(context, path, ok::fs::NodeType::directory, 0755, 0, 0); !status)
    {
        return status;
    }
    auto created = vfs.try_stat_absolute(path, context.credentials, ok::fs::FinalComponent::no_follow);
    if (!created.result)
    {
        return created.result.status();
    }
    return validate(created.result.value(), true);
}

ok::Status publish_inventory(ok::fs::VirtualFileSystem& vfs, const ok::fs::ResolveContext& context)
{
    // /run is fresh RAM. Publish metadata only, never an alias of the writer.
    if (!disks.count)
    {
        return {};
    }
    std::array<char, 2048> text{};
    ok::usize used = 0;
    const auto number = [&](ok::u64 value)
    {
        char digits[20];
        ok::usize count = 0;
        do
        {
            digits[count++] = static_cast<char>('0' + value % 10);
            value /= 10;
        } while (value);
        text[used++] = ' ';
        while (count)
        {
            text[used++] = digits[--count];
        }
    };
    for (ok::usize i = 0; i < disks.count; ++i)
    {
        const auto& disk = disks.entries[i];
        if (used + disk.name.size() + 34 > text.size())
        {
            return ok::Status::no_space("disk inventory");
        }
        for (char c : disk.name)
        {
            text[used++] = c;
        }
        number(disk.logical_bytes);
        number(disk.device->geometry().block_count);
        number(i == disks.selected);
        number(i == disks.selected ? partition_number : 0);
        text[used++] = '\n';
    }
    constexpr auto path = "/run/disks";
    if (auto status = vfs.create(context, path, ok::fs::NodeType::regular, 0644, 0, 0); !status)
    {
        return status;
    }
    return vfs.write_file(path, std::as_bytes(std::span(text).first(used)));
}

ok::Status mount_runtime_directory(ok::fs::VirtualFileSystem& vfs)
{
    if (run_attachment.valid())
    {
        return ok::Status::busy("volatile runtime directory is already attached");
    }
    ok::fs::ResolveContext context{.credentials = {.uid = 0, .gid = 0}, .check_search = true};
    if (auto status = ensure_runtime_mountpoint(vfs, context, "/run"); !status)
    {
        return status;
    }
    auto attached = vfs.mount_ram_owned("/run", 0755, 0, 0);
    if (!attached)
    {
        return attached.status();
    }
    run_attachment = attached.value();
#ifdef OS_NET_DHCP
    if (auto* node = vfs.lookup("/etc/net.user"))
    {
        const auto metadata = node->metadata();
        if (metadata.type == ok::fs::NodeType::regular && !metadata.uid && !(metadata.mode & 0022u))
        {
            std::array<char, 64> prefix{};
            auto size = node->read_chunk(0, std::as_writable_bytes(std::span{prefix}));
            if (size && size.value() <= prefix.size())
            {
                os::boot::network_policy.parse({prefix.data(), size.value()});
            }
        }
    }
#endif
#ifdef OS_SETUP_TARGET
    if (auto status = os::boot::setup::publish(vfs, context); !status)
    {
        return status;
    }
#endif
    os::boot::media::publish(vfs, context);
    if (auto status = publish_inventory(vfs, context); !status)
    {
        return status;
    }
    if (auto status = vfs.create(context, "/run/user", ok::fs::NodeType::directory, 0755, 0, 0); !status)
    {
        return status;
    }
    if (auto status = vfs.create(context, "/run/user/1000", ok::fs::NodeType::directory, 0700, 1000, 1000); !status)
    {
        return status;
    }
    report("OK_RUN source=ram mode=volatile pathname_sockets=bounded\n");
    // The kernel's character devices over the image's /dev: null, zero, full,
    // tty, console, ptmx and the pts directory. The kernel terminal namespace
    // is attached before mounting so /dev/pts lists the PTY slaves; nothing is
    // mounted at /dev/pts.
    auto status = device_filesystem.attach_terminals(vfs);
    if (status)
    {
        status = vfs.mount("/dev", device_filesystem.root());
    }
    if (!status)
    {
        char text[96]{};
        const auto message = status.message();
        for (ok::usize i = 0; i < message.size() && i + 1 < sizeof(text); ++i)
        {
            text[i] = message[i];
        }
        report("OK_DEV_FAIL ");
        report(text);
        report("\n");
        return status;
    }
    // Borrowed provider nodes cannot be released by owned-mount retirement.
    journal_borrowed_children = journal_attachment.valid();
    report("OK_DEV source=kernel devices=null,zero,full,tty,console,ptmx,pts\n");
    // The kernel's CPU attributes (/sys/devices/system/cpu): cpuN/online
    // writes reach the CPU hotplug service; root only.
    status = ensure_runtime_mountpoint(vfs, context, "/sys");
    if (status)
    {
        status = vfs.mount("/sys", cpu_filesystem.root());
    }
    if (!status)
    {
        char text[96]{};
        const auto message = status.message();
        for (ok::usize i = 0; i < message.size() && i + 1 < sizeof(text); ++i)
        {
            text[i] = message[i];
        }
        report("OK_SYS_FAIL ");
        report(text);
        report("\n");
        return status;
    }
    report("OK_SYS source=kernel tree=devices/system/cpu\n");
    // Processes, CPU time and memory, read-only and for every user
    // (docs/modules/procfs.md in the kernel).
    status = ensure_runtime_mountpoint(vfs, context, "/proc");
    if (status)
    {
        status = vfs.mount("/proc", ok::kernel_procfs.root());
    }
    if (!status)
    {
        char text[96]{};
        const auto message = status.message();
        for (ok::usize i = 0; i < message.size() && i + 1 < sizeof(text); ++i)
        {
            text[i] = message[i];
        }
        report("OK_PROC_FAIL ");
        report(text);
        report("\n");
        return status;
    }
    report("OK_PROC source=kernel\n");
    return {};
}

// A no-RTC machine can use the validated volume's last write time as a
// provisional metadata clock. Login/security services must still wait for a
// trusted time source; this anchor carries no accuracy guarantee.
bool realtime_for_root(ok::u32 last_write_seconds)
{
    if (auto status = ok::arch::initialize_clock(); !status)
    {
        return false;
    }
    static_cast<void>(ok::arch::initialize_realtime());
    if (ok::arch::realtime_sample())
    {
        return true;
    }
    if (last_write_seconds < 1577836800u || last_write_seconds > 0x7fffffffu)
    {
        return false;
    }
    auto point = ok::arch::monotonic_sample();
    if (!point || !ok::arch::set_realtime({last_write_seconds, 0}, point.value()))
    {
        return false;
    }
    report("OK_STORAGE_CLOCK source=ext4-last-write provisional=1\n");
    return true;
}

[[maybe_unused]] ok::Status mount_journalled_root(
    ok::driver::BlockDevice& disk,
    ok::fs::VirtualFileSystem& vfs,
    ok::u32 last_write_seconds
)
{
    if (journal_constructed)
    {
        return ok::Status::busy("journalled root storage already constructed");
    }
    const auto geometry = disk.geometry();
    if (geometry.block_size != 512 || !geometry.writable)
    {
        return ok::Status::unsupported("journalled root requires writable 512-byte sectors");
    }
    auto key = journal_registry.register_device(disk, 1, 1024);
    if (!key)
    {
        return key.status();
    }
    auto* common = ::new (journal_common_storage.data()) JournalRoot::CommonStorage{};
    auto* filesystem = ::new (journal_storage.data()) JournalRoot{*common};
    journal_constructed = true;
    if (auto status = filesystem->mount(journal_registry, key.value(), {0, geometry.block_count}); !status)
    {
        return status;
    }
    auto root = filesystem->retain_root();
    if (!root)
    {
        return root.status();
    }
    auto attachment = vfs.mount_owned("/", std::move(root.value()));
    if (!attachment)
    {
        return attachment.status();
    }
    journal_attachment = attachment.value();
    journal_vfs = &vfs;
    journal_device = &disk;
    journal_geometry = geometry;
    journal_registration = key.value();
    vfs.set_mode(ok::fs::FileSystemMode::ext4_journaled);
    static_cast<void>(realtime_for_root(last_write_seconds));
    report_source();
    report(" filesystem=ext4 mode=rw journal=ordered-data\n");
    auto runtime = mount_runtime_directory(vfs);
    if (runtime)
    {
        journal_boot_complete = true;
    }
    return runtime;
}
} // namespace

#ifdef OS_RECOVERY_TARGET
// Publish unpartitioned recovery targets under their boot names.
static ok::Status publish_raw_disk(ok::fs::VirtualFileSystem& vfs, ok::driver::BlockDevice& device)
{
    auto* tail = &raw_disk;
    ok::usize additional = 0;
    const auto attach = [&](ok::driver::BlockDevice& target, std::string_view name) -> ok::Status
    {
        if (tail->device())
        {
            if (additional == std::size(more_raw))
            {
                return ok::Status::no_space("too many recovery disks");
            }
            tail->next = &more_raw[additional++];
            tail = tail->next;
        }
        if (auto status = tail->attach(target, name, additional + 2); !status)
        {
            return status;
        }
        report("OK_RECOVERY target=raw device=/disk/");
        report(name);
        report(" sectors=");
        report_unsigned(static_cast<ok::usize>(tail->sectors()));
        report("\n");
        return {};
    };
    if (auto status = attach(device, disks.count ? disks.entries[disks.selected].name : "vda"); !status)
    {
        return status;
    }
    for (ok::usize i = 0; i < disks.count; ++i)
    {
        if (i != disks.selected && raw_candidates[i])
        {
            if (auto status = attach(*disks.entries[i].device, disks.entries[i].name); !status)
            {
                return status;
            }
        }
    }
    if (auto status =
            ensure_runtime_mountpoint(vfs, {.credentials = {.uid = 0, .gid = 0}, .check_search = true}, "/disk");
        !status)
    {
        return status;
    }
    if (auto status = vfs.mount("/disk", raw_disk.root()); !status)
    {
        return status;
    }
    raw_disk_vfs = &vfs;
    raw_disk_published = true;
    return {};
}
#endif

// Ext4 supplies the system root; FAT media is mounted beneath the archive root
// at /media with fixed mount permissions. Validation failures never format media.
static ok::Status mount_boot_root(ok::fs::VirtualFileSystem& vfs)
{
    // Driver modules load from the boot archive before a disk root covers it.
    if (auto status = os::boot::preload_driver_modules(); !status)
    {
        return status;
    }
    auto driver = os::boot::acquire_block_driver();
    if (!driver)
    {
        if (driver.status().code() != ok::StatusCode::not_found
            && driver.status().code() != ok::StatusCode::unsupported)
        {
            return driver.status();
        }
#if defined(OS_PRODUCT_ROOT) || defined(OS_SETUP_TARGET)
        return driver.status();
#endif
        report("OK_STORAGE source=archive reason=no-supported-device\n");
        return mount_runtime_directory(vfs);
    }
    Super super{};
    bool fat{};
    if (auto status = select_root(super, fat); !status.ok())
    {
        return status;
    }
    os::boot::media::collect();
    auto* disk = &driver.value()->device();
    report("OK_BOOT_DISK name=");
    report(disks.entries[disks.selected].name);
    report(" partition=");
    report_unsigned(partition_number);
    report("\n");
    if (super[56] != std::byte{0x53} || super[57] != std::byte{0xef})
    {
#ifdef OS_PRODUCT_ROOT
        return ok::Status::unsupported("product requires an ext4 root disk");
#endif
        if (fat)
        {
            if (auto status = media_filesystem.mount(*disk, true); !status)
            {
                return status;
            }
            auto existing = vfs.try_stat_absolute("/media", {.uid = 0, .gid = 0}, ok::fs::FinalComponent::no_follow);
            if (!existing.result)
            {
                if (existing.result.status().code() != ok::StatusCode::not_found)
                {
                    return existing.result.status();
                }
                if (auto status = vfs.create({}, "/media", ok::fs::NodeType::directory, 0755, 0, 0); !status)
                {
                    return status;
                }
            }
            else if (existing.result.value().type != ok::fs::NodeType::directory)
            {
                return ok::Status::not_directory("FAT mount point must be a directory");
            }
            if (auto status = vfs.mount("/media", *media_filesystem.root()); !status)
            {
                return status;
            }
            report_source();
            report(
                media_filesystem.info().variant == ok::fs::FatVariant::fat32
                    ? " filesystem=fat32 mode=rw mount=/media\n"
                    : " filesystem=exfat mode=rw mount=/media\n"
            );
        }
        else
        {
            report("OK_STORAGE source=archive reason=unrecognized-media\n");
#ifdef OS_RECOVERY_TARGET
            if (auto status = publish_raw_disk(vfs, *disk); !status)
            {
                return status;
            }
#endif
        }
        return mount_runtime_directory(vfs);
    }
    [[maybe_unused]] const ok::u32 last_write_seconds =
        std::to_integer<ok::u32>(super[48]) | (std::to_integer<ok::u32>(super[49]) << 8)
        | (std::to_integer<ok::u32>(super[50]) << 16) | (std::to_integer<ok::u32>(super[51]) << 24);
    const bool journalled = (std::to_integer<ok::u8>(super[92]) & 0x04u) != 0;
#ifdef OK_JOURNAL_ROOT_MOUNTED_METADATA
    // Retained qualification lane: the Linux-activated 1 KiB image on the
    // bounded mounted-metadata provider.
    if (journalled)
    {
        return mount_journalled_root(*disk, vfs, last_write_seconds);
    }
#endif
    // The kernel selects its writer from the volume: a journal selects the
    // durable profile (JBD2 ordered mode, replay at mount), no journal the
    // legacy writer. Neither falls back to the other after a mount failure.
    // The kernel answers Linux stat only for ext4 metadata whose timestamps it
    // maintains, so an image with the musl userland needs a maintained root.
    // That policy needs an active realtime sample, physical or provisional;
    // without either the unqualified writer remains and says so. okcrt-only
    // images keep the unqualified root. Neither falls back after failure.
#ifdef OK_MAINTAINED_ROOT
    const bool maintained = realtime_for_root(last_write_seconds);
#else
    constexpr bool maintained = false;
#endif
#ifdef OS_RECOVERY_TARGET
    if (!maintained)
    {
        return ok::Status::unsupported("the recovery target needs a metadata clock");
    }
#endif
    ok::fs::Ext4MountOptions options{
        true,
        maintained ? ok::fs::Ext4TimestampPolicy::maintained : ok::fs::Ext4TimestampPolicy::unqualified
    };
    // A journalled root caches file pages in kernel frames (write-back) and
    // batches operations; sync, fsync, size and age commit them.
    options.page_memory = ok::fs::storage_page_memory();
    if (auto status = root_filesystem.mount(*disk, options); !status.ok())
    {
        return status;
    }
#ifdef OS_RECOVERY_TARGET
    // The recovery image (docs/PACKAGES.md) keeps its boot archive as the
    // root and mounts the disk beneath it at /target, where the installer
    // lays down a system. Only a journalled volume (the durable writer) is
    // accepted; halt seals it like a durable root.
    if (!journalled)
    {
        return ok::Status::unsupported("the recovery target must be a journalled ext4 volume");
    }
    if (auto status =
            ensure_runtime_mountpoint(vfs, {.credentials = {.uid = 0, .gid = 0}, .check_search = true}, "/target");
        !status)
    {
        return status;
    }
    if (auto status = vfs.mount("/target", *root_filesystem.root()); !status.ok())
    {
        return status;
    }
#else
    if (auto status = vfs.mount("/", *root_filesystem.root()); !status.ok())
    {
        return status;
    }
#endif
    if (root_filesystem.durable_report().profile == ok::fs::Ext4WriterProfile::durable)
    {
        // On the recovery image the durable volume is /target, not the root;
        // the clean seal below freezes it in place all the same.
        durable_root = true;
        // An idle batch commits by age from the kernel's housekeeping pass.
        ok::fs::set_storage_housekeeping([](void*, ok::u64 now) { return root_filesystem.commit_due(now); }, nullptr);
        durable_vfs = &vfs;
        durable_device = disk;
        durable_geometry = disk->geometry();
    }
    vfs.set_mode(ok::fs::FileSystemMode::ext4_read_write);
    const auto durable = root_filesystem.durable_report();
    if (durable.profile == ok::fs::Ext4WriterProfile::durable)
    {
        report_source();
        report(" filesystem=ext4 mode=rw journal=ordered writer=durable");
        report(durable.metadata_csum ? " csum=1" : " csum=0");
        report(durable.dir_index ? " htree=1" : " htree=0");
        report(" replayed=");
        report_unsigned(durable.replayed_transactions);
        report(" orphans=");
        report_unsigned(durable.reclaimed_orphans);
        report(durable.write_back ? " writeback=page-cache" : " writeback=none");
        report("\n");
    }
    else
    {
        if (journalled)
        {
            return ok::Status::fault("journalled ext4 root did not select the durable writer");
        }
        report_source();
        report(" filesystem=ext4 mode=rw journal=none\n");
    }
#ifdef OK_MAINTAINED_ROOT
    report(
        maintained ? "OK_ROOT_TIMESTAMPS policy=maintained\n"
                   : "OK_ROOT_TIMESTAMPS policy=unqualified reason=no-clock\n"
    );
#endif
#ifdef OS_RECOVERY_TARGET
    if (durable.profile == ok::fs::Ext4WriterProfile::durable)
    {
        report("OK_RECOVERY target=/target filesystem=ext4 writer=durable\n");
    }
#endif
    auto runtime = mount_runtime_directory(vfs);
    if (runtime && durable_root)
    {
        durable_boot_complete = true;
    }
    return runtime;
}

extern "C" ok::Status ok_boot_filesystem(ok::fs::VirtualFileSystem& vfs)
{
    auto status = mount_boot_root(vfs);
#if !defined(OS_RECOVERY_TARGET) && !defined(OS_SETUP_TARGET)
    if (status && durable_root && os::boot::media::available() && ensure_runtime_mountpoint(vfs, {}, "/media"))
    {
        os::boot::media::attach(vfs);
    }
#endif
#ifdef OS_PRODUCT_ROOT
    const bool mounted = status.ok();
    if (mounted)
    {
        auto init = vfs.try_stat_absolute("/init", {.uid = 0, .gid = 0}, ok::fs::FinalComponent::no_follow);
        if (!init.result)
        {
            status = init.result.status();
        }
        else if (init.result.value().type != ok::fs::NodeType::regular || !(init.result.value().mode & 0111))
        {
            status = ok::Status::fault("expected a regular executable file");
        }
    }
    if (!status)
    {
        report(mounted ? "Boot stopped: cannot use /init (status " : "Boot stopped: no usable ext4 root (status ");
        report_unsigned(static_cast<ok::u32>(status.code()));
        report("): ");
        for (char character : status.message())
        {
            ok_platform_console_write_char(character);
        }
        report("\nAttach a writable ObfuscationOS disk.img and restart.\n");
        // The kernel tolerates unsupported userland, but the product requires its disk.
        return ok::Status::fault(status.message());
    }
#endif
    return status;
}

// PREPARE can race I/O on any CPU. Only CPU 0 checks drained queues and seals.
static ok::Status storage_available()
{
    if (storage_shutdown_phase == StorageShutdownPhase::failed)
    {
        return storage_shutdown_failure;
    }
    if (storage_shutdown_phase != StorageShutdownPhase::idle)
    {
        return ok::Status::busy("storage shutdown has already consumed its owners");
    }
    return {};
}

static ok::Status storage_capability(ok::fs::VirtualFileSystem& vfs, ok::SystemPowerAction action)
{
    if (auto status = storage_available(); !status)
    {
        return status;
    }
    if (auto status = admit_shutdown_action(action); !status)
    {
        return status;
    }
    if (durable_root)
    {
        return admit_durable_shutdown(vfs, false);
    }
#ifdef OS_RECOVERY_TARGET
    if (raw_disk_published)
    {
        auto* driver = raw_owner(vfs);
        return driver ? driver->shutdown_capability() : ok::Status::unsupported("raw disk owner changed");
    }
#endif
    if (auto status = journal_owner(vfs); !status)
    {
        return status;
    }
    auto* driver = driver_for(journal_device);
    return driver ? driver->shutdown_capability() : ok::Status::unsupported("journalled disk owner changed");
}

static ok::Status storage_preflight(ok::fs::VirtualFileSystem& vfs, ok::SystemPowerAction action)
{
    if (auto status = storage_available(); !status)
    {
        return status;
    }
    return admit_shutdown_storage(vfs, action);
}

static ok::Status storage_seal(ok::fs::VirtualFileSystem& vfs, const ok::ShutdownStorageBarrier& barrier)
{
    const auto& ticket = barrier.ticket();
    if (!ticket.coordinator || !ticket.owner.runtime || !ticket.owner.incarnation || ticket.owner.process != 1
        || !ticket.owner.leader || !ticket.generation)
    {
        return ok::Status::denied("storage shutdown requires an original coordinator barrier");
    }
    if (storage_shutdown_phase == StorageShutdownPhase::failed)
    {
        return storage_shutdown_failure;
    }
    if (storage_shutdown_phase == StorageShutdownPhase::sealed)
    {
        return storage_shutdown_ticket == ticket
                   ? ok::Status{}
                   : ok::Status::denied("storage shutdown barrier differs from its sealed generation");
    }
    if (storage_shutdown_phase != StorageShutdownPhase::idle)
    {
        return ok::Status::busy("storage shutdown callback is active");
    }
    if (auto status = admit_shutdown_action(ticket.action); !status)
    {
        return status;
    }
    storage_shutdown_ticket = ticket;
    // Latch before the final admission callbacks. A reentrant or later call
    // cannot repeat any attempted detach, including failure after consumption.
    storage_shutdown_phase = StorageShutdownPhase::detaching_run;
    if (auto status = admit_shutdown_storage(vfs, ticket.action); !status)
    {
        return storage_shutdown_fail(status);
    }
    if (auto status = vfs.shutdown_reference_status(); !status)
    {
        return storage_shutdown_fail(status);
    }
    if (auto status = vfs.detach(run_attachment); !status)
    {
        return storage_shutdown_fail(status);
    }
    storage_shutdown_phase = StorageShutdownPhase::detaching_root;
    if (durable_root)
    {
        // Durable root: commit, write every page home, empty the journal and
        // clear needs_recovery; the volume stays mounted and refuses writes.
        storage_shutdown_phase = StorageShutdownPhase::freezing;
        if (auto status = root_filesystem.freeze_clean(); !status)
        {
            return storage_shutdown_fail(status);
        }
        if (!root_filesystem.durable_report().frozen)
        {
            return storage_shutdown_fail(ok::Status::fault("durable root did not publish its clean seal"));
        }
        storage_shutdown_phase = StorageShutdownPhase::resetting;
        auto* driver = driver_for(durable_device);
        if (driver == nullptr)
        {
            return storage_shutdown_fail(
                ok::Status::unsupported("durable root block device is not the published module device")
            );
        }
        if (auto status = driver->stop_shutdown(); !status)
        {
            return storage_shutdown_fail(status);
        }
        storage_shutdown_phase = StorageShutdownPhase::sealed;
        report("OK_STORAGE_SHUTDOWN scope=provider state=clean_sealed platform=0 writer=durable\n");
#ifdef OS_RECOVERY_TARGET
        report("OK_RECOVERY_SHUTDOWN target=/target state=clean_sealed\n");
#endif
        return {};
    }
#ifdef OS_RECOVERY_TARGET
    if (raw_disk_published)
    {
        // The raw disk has no filesystem state: everything written was
        // flushed by fsync or the preflight; then stop the driver. /disk
        // stays mounted; its writes now fail.
        storage_shutdown_phase = StorageShutdownPhase::freezing;
        bool lost = false;
        for (auto* volume = &raw_disk; volume; volume = volume->next)
        {
            lost |= volume->lost;
            if (volume->dirty())
            {
                return storage_shutdown_fail(
                    ok::Status::busy("raw recovery disk was written after the shutdown preflight")
                );
            }
        }
        storage_shutdown_phase = StorageShutdownPhase::resetting;
        auto* driver = driver_for(raw_disk.device());
        if (driver == nullptr)
        {
            return storage_shutdown_fail(
                ok::Status::unsupported("raw recovery disk is not the published module device")
            );
        }
        if (auto status = driver->stop_shutdown(); !status)
        {
            return storage_shutdown_fail(status);
        }
        storage_shutdown_phase = StorageShutdownPhase::sealed;
        report(
            lost ? "OK_RECOVERY_SHUTDOWN target=raw state=lost\n" : "OK_RECOVERY_SHUTDOWN target=raw state=flushed\n"
        );
        return {};
    }
#endif
    if (auto status = vfs.detach(journal_attachment); !status)
    {
        return storage_shutdown_fail(status);
    }
    if (auto status = vfs.shutdown_reference_status(); !status)
    {
        return storage_shutdown_fail(status);
    }
    storage_shutdown_phase = StorageShutdownPhase::freezing;
    auto& filesystem = original_journal_root();
    if (auto status = filesystem.freeze_clean(); !status)
    {
        return storage_shutdown_fail(status);
    }
    if (filesystem.report().phase != ok::fs::Ext4MountPhase::clean_sealed)
    {
        return storage_shutdown_fail(ok::Status::fault("original journalled provider did not publish clean seal"));
    }
    storage_shutdown_phase = StorageShutdownPhase::resetting;
    auto* driver = driver_for(journal_device);
    if (driver == nullptr)
    {
        return storage_shutdown_fail(
            ok::Status::unsupported("journalled block device is not the published module device")
        );
    }
    if (auto status = driver->stop_shutdown(); !status)
    {
        return storage_shutdown_fail(status);
    }
    storage_shutdown_phase = StorageShutdownPhase::sealed;
    report("OK_STORAGE_SHUTDOWN scope=provider state=clean_sealed platform=0\n");
    return {};
}

namespace os::boot
{
ok::Status DistributionRuntime::shutdown_storage_capability(
    ok::fs::VirtualFileSystem& vfs,
    ok::SystemPowerAction action
)
{
    return storage_capability(vfs, action);
}

ok::Status DistributionRuntime::shutdown_storage_preflight(ok::fs::VirtualFileSystem& vfs, ok::SystemPowerAction action)
{
    return storage_preflight(vfs, action);
}

ok::Status DistributionRuntime::shutdown_storage_seal(
    ok::fs::VirtualFileSystem& vfs,
    const ok::ShutdownStorageBarrier& barrier
)
{
    if (auto status = storage_seal(vfs, barrier); !status)
    {
        return status;
    }
#if defined(OS_SETUP_TARGET)
    if (!setup::failure)
    {
        return setup::failure;
    }
#elif !defined(OS_RECOVERY_TARGET)
    if (!media::failure)
    {
        return media::failure;
    }
#endif
    return unused_playback_status();
}
} // namespace os::boot
