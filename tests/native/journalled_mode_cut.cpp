#include <ok/arch/arch.hpp>
#include <ok/arch/clock.hpp>
#include <ok/arch/realtime.hpp>
#include <ok/core/entry.hpp>
#include <ok/core/module.hpp>
#include <ok/fs/ext4/mount.hpp>
#include <ok/user/runtime.hpp>
#include "../../drivers/virtio/block.hpp"
#include "journalled_mode_fixture.hpp"

#include <new>

using namespace ok;
extern "C" void ok_platform_console_init();
extern "C" void ok_platform_console_write_char(char);
extern "C" void ok_platform_debug_exit(u32);
extern "C" const std::byte jmode_archive_start[], jmode_archive_end[];

#ifndef JMODE_UID
#define JMODE_UID 1000
#endif
#ifndef JMODE_NEGATIVE_CLOCK
#define JMODE_NEGATIVE_CLOCK 0
#endif
static_assert(JMODE_UID == 0 || JMODE_UID == 1000);
static_assert(!JMODE_NEGATIVE_CLOCK || JMODE_UID == 0);
#ifndef JMODE_CUT_AFTER
#error "An explicit completed-transport cut is required"
#endif
static_assert(JMODE_CUT_AFTER >= 1 && JMODE_CUT_AFTER <= 20);
static_assert(JMODE_UID == 1000 && !JMODE_NEGATIVE_CLOCK);

namespace
{
void emit(std::string_view text)
{
    for (char value : text)
    {
        ok_platform_console_write_char(value);
    }
}

void number(u64 value)
{
    char digits[20];
    usize count{};
    do
    {
        digits[count++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value);
    while (count)
    {
        ok_platform_console_write_char(digits[--count]);
    }
}

void field(std::string_view name, u64 value)
{
    emit(" ");
    emit(name);
    emit("=");
    number(value);
}

[[noreturn]] void stop(bool success)
{
    ok_platform_debug_exit(success ? 0x10u : 0x11u);
    for (;;)
    {
        asm volatile("" ::: "memory");
    }
}

void check(bool success, std::string_view reason)
{
    if (success)
    {
        return;
    }
    emit("JMODE_FIXTURE_FAIL reason=");
    emit(reason);
    emit("\n");
    stop(false);
}

u16 little16(const std::byte* p)
{
    return std::to_integer<u16>(p[0]) | (std::to_integer<u16>(p[1]) << 8);
}

u32 little32(const std::byte* p)
{
    return little16(p) | (u32{little16(p + 2)} << 16);
}

// Every event describes a completed call to the actual Virtio transport. The
// wrapper neither manufactures successful completions nor modifies the payload.
class ObservedDevice final : public driver::BlockDevice
{
public:
    void bind(driver::BlockDevice& device)
    {
        check(!device_, "single transport binding");
        device_ = &device;
    }

    driver::BlockGeometry geometry() const override
    {
        return device_->geometry();
    }

    Status read_blocks(u64 sector, std::span<std::byte> bytes) override
    {
        return device_->read_blocks(sector, bytes);
    }

    Status write_blocks(u64 sector, std::span<const std::byte> bytes) override
    {
        const auto status = device_->write_blocks(sector, bytes);
        ++ordinal;
        ++writes;
        const auto crc = fs::jbd2::detail::crc32c(~u32{0}, {reinterpret_cast<const u8*>(bytes.data()), bytes.size()});
        emit("JMODE_IO");
        field("ordinal", ordinal);
        emit(" kind=write");
        field("sector", sector);
        field("bytes", bytes.size());
        field("crc32c", crc);
        field("status", static_cast<u32>(status.code()));
        emit("\n");
        if (status)
        {
            inode(sector, bytes, journalled_fixture::seed);
            inode(sector, bytes, journalled_fixture::other_owner);
        }
        cut_after_completion(status);
        return status;
    }

    Status flush() override
    {
        const auto status = device_->flush();
        ++ordinal;
        ++flushes;
        emit("JMODE_IO");
        field("ordinal", ordinal);
        emit(" kind=flush sector=0 bytes=0 crc32c=0");
        field("status", static_cast<u32>(status.code()));
        emit("\n");
        cut_after_completion(status);
        return status;
    }

    u64 ordinal{}, writes{}, flushes{};

private:
    void cut_after_completion(Status status)
    {
        if (ordinal != JMODE_CUT_AFTER)
        {
            return;
        }
        check(status.ok(), "selected transport completion failed");
        // This software boundary follows the real synchronous device call.
        // It performs no extra device I/O and never returns to the caller.
        arch::ArchOperations operations;
        operations.disable_interrupts();
        emit("JMODE_CUT");
        field("ordinal", ordinal);
        field("writes", writes);
        field("flushes", flushes);
        emit("\n");
        for (;;)
        {
            asm volatile("" ::: "memory");
        }
    }

    void inode(u64 sector, std::span<const std::byte> bytes, journalled_fixture::Inode target)
    {
        const auto home = journalled_fixture::origin + target.block * 2;
        if (sector > home || home - sector > bytes.size() / 512)
        {
            return;
        }
        const auto offset = static_cast<usize>((home - sector) * 512) + target.offset;
        if (offset > bytes.size() || bytes.size() - offset < 256)
        {
            return;
        }
        const auto* p = bytes.data() + offset;
        emit("JMODE_INODE");
        field("io", ordinal);
        field("inode", target.number);
        field("mode", little16(p));
        field("uid", little16(p + 2) | (u32{little16(p + 120)} << 16));
        field("gid", little16(p + 24) | (u32{little16(p + 122)} << 16));
        field("ctime_sec", little32(p + 12));
        field("ctime_nsec", little32(p + 132) >> 2);
        field("version", little32(p + 36) | (u64{little32(p + 152)} << 32));
        emit("\n");
    }

    driver::BlockDevice* device_{};
};

using Mount = fs::Ext4MountedMetadata<1>;
ObservedDevice transport;
Mount::Registry registry;
alignas(Mount) std::array<std::byte, sizeof(Mount)> filesystem_storage{};
Mount* filesystem{};
time::RealtimeInfo initial_clock;

class Fixture final : public KernelExtension
{
public:
    Status start(Kernel& kernel) override
    {
        check(!kernel_, "single fixture start");
        kernel_ = &kernel;
        usize count{};
        for (const auto& process : kernel.scheduler().processes())
        {
            if (const auto* main = process.main_thread(); main && main->native_active)
            {
                ++count;
                pid_ = process.pid();
                check(
                    process.name() == "init" && process.parent_pid() == 0
                        && process.resources().personality == sched::UserPersonality::linux,
                    "direct Linux executable identity"
                );
            }
        }
        check(count == 1, "unique initial Linux process");
        auto reaper = kernel.scheduler().create_process("jmode-fixture-reaper", {});
        check(reaper.ok(), "reaper reservation");
        reaper_ = reaper.value();
        auto* process = kernel.scheduler().find(pid_);
        auto* owner = kernel.scheduler().find(reaper_);
        check(process && owner && owner->add_child(pid_).ok(), "fixture child reservation");
        process->set_parent(reaper_);
        const auto credentials = JMODE_UID ? user::default_user_credentials() : user::root_credentials();
        check(kernel.scheduler().set_credentials(pid_, credentials).ok(), "initial user credentials");
        emit("JMODE_CREDENTIALS");
        field("uid", JMODE_UID);
        field("euid", JMODE_UID);
        field("gid", JMODE_UID);
        field("egid", JMODE_UID);
        emit(" before-entry=1 personality=linux\n");
        return {};
    }

    bool after_step()
    {
        check(ok_userland_status().ok(), "runtime status");
        const auto* process = kernel_->scheduler().find(pid_);
        check(process != nullptr, "child retained");
        const auto& c = process->credentials();
        check(
            c.uid == JMODE_UID && c.euid == JMODE_UID && c.suid == JMODE_UID && c.gid == JMODE_UID
                && c.egid == JMODE_UID && c.sgid == JMODE_UID && !c.kernel_space,
            "retained process credentials"
        );
        check(process->resources().personality == sched::UserPersonality::linux, "retained Linux personality");
        const auto active = arch::realtime_clock_info();
        check(
            active.origin == time::RealtimeOrigin::administrator_software && active.state == initial_clock.state,
            "retained active software clock"
        );
        if (JMODE_UID)
        {
            check(active.wall_generation == initial_clock.wall_generation, "unprivileged clock identity");
        }
        if (process->state() != sched::ProcessState::zombie)
        {
            return false;
        }
        check(process->wait_status() == 0, "user exit status");
        const auto mounted = filesystem->report();
        constexpr u64 mutations = JMODE_NEGATIVE_CLOCK ? 0 : JMODE_UID ? 5 : 7;
        check(
            mounted.phase == fs::Ext4MountPhase::readable && mounted.status.ok() && mounted.published
                && !mounted.reading && mounted.epoch == mutations + 1,
            "healthy completed mount epoch"
        );
        check(
            transport.writes == mutations * 11 && transport.flushes == mutations * 9 + 2,
            "completed transaction and user fsync counts"
        );
        auto waited = kernel_->scheduler().wait_process(reaper_, pid_);
        check(waited && waited.value() == 0, "fixture reap");
        emit("JMODE_FIXTURE_PASS");
        field("uid", JMODE_UID);
        emit(" exit=0 reaped=1 personality=linux");
        field("epoch", mounted.epoch);
        field("writes", transport.writes);
        field("flushes", transport.flushes);
        emit("\n");
        return true;
    }

private:
    Kernel* kernel_{};
    sched::ProcessId pid_{}, reaper_{};
};
} // namespace

extern "C" Status ok_boot_filesystem(fs::VirtualFileSystem& vfs)
{
    if (auto status = arch::initialize_clock(); !status)
    {
        return status;
    }
    static_cast<void>(arch::initialize_realtime());
    auto anchor = arch::monotonic_sample();
    if (!anchor)
    {
        return anchor.status();
    }
    if (auto status = arch::set_realtime({JMODE_NEGATIVE_CLOCK ? -123456789 : 1700000000, 123456789}, anchor.value());
        !status)
    {
        return status;
    }
    initial_clock = arch::realtime_clock_info();
    check(initial_clock.origin == time::RealtimeOrigin::administrator_software, "explicit software clock");
    auto disk = os::drivers::probe_virtio_block();
    if (!disk)
    {
        return disk.status();
    }
    transport.bind(*disk.value());
    check(!filesystem, "single maintained mount construction");
    filesystem = ::new (filesystem_storage.data()) Mount{fs::Ext4MountedPolicy::maintained_noatime};
    auto key = registry.register_device(transport, 17, 1024);
    if (!key)
    {
        return key.status();
    }
    if (auto status =
            filesystem->mount(registry, key.value(), {journalled_fixture::origin, journalled_fixture::sectors});
        !status)
    {
        return status;
    }
    auto* root = filesystem->root();
    check(root != nullptr, "maintained side mount root");
    for (const auto path : {"/journal", "/alias"})
    {
        if (auto status = vfs.create(path, fs::NodeType::directory); !status)
        {
            return status;
        }
        if (auto status = vfs.mount(path, *root); !status)
        {
            return status;
        }
    }
    check(!transport.writes && !transport.flushes && filesystem->report().epoch == 1, "read-only mount admission");
    emit("JMODE_STORAGE virtio=1 policy=maintained-noatime aliases=2 root=archive clock=administrator-software\n");
    return {};
}

extern "C" [[noreturn]] void kernel_main()
{
    ok_platform_console_init();
    emit("JMODE_FIXTURE_BEGIN scope=actual-musl-user-mode");
    field("sdk", kernel_module_abi_version);
    emit(" sdk-only=1");
    field("uid", JMODE_UID);
    emit(JMODE_NEGATIVE_CLOCK ? " clock=negative\n" : " clock=in-range\n");
    check(user::native::prepare_memory().ok(), "native memory preparation");
    Fixture fixture;
    KernelEntryConfig config{};
    config.mode = KernelBootMode::normal;
    config.kernel.architecture = arch::configured_architecture();
    config.kernel.extension = &fixture;
    check(ok_kernel_entry(config).ok(), "kernel boot");
    check(
        ok_start_userland({jmode_archive_start,
                           static_cast<usize>(jmode_archive_end - jmode_archive_start),
                           "/bin/musl-journalled-mode"})
            .ok(),
        "Linux archive loader"
    );
    check(ok_start_boot_extension().ok(), "initial credential fixture");
    for (;;)
    {
        static_cast<void>(ok_step_userland());
        if (fixture.after_step())
        {
            stop(true);
        }
    }
}
