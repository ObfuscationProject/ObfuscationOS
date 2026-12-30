// Compile actual storage.cpp against real exported SDK status/ticket/barrier
// types and hosted VFS/provider/transport boundaries; no target code executes.
#include <ok/arch/clock.hpp>
#include <ok/arch/realtime.hpp>
#include "hosted/native_shutdown_storage_seams.hpp"

#include <cassert>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>

namespace ok::user
{
// Exercise the real private barrier constructor at its existing friend seam.
class NativeShutdownServices
{
public:
    static ShutdownStorageBarrier barrier(ShutdownTicket ticket)
    {
        return ShutdownStorageBarrier{ticket};
    }
};
} // namespace ok::user

#include "../modules/boot/setup.hpp"
#include "../modules/boot/storage.cpp"

namespace
{
class Disk final
    : public ok::driver::BlockDevice
    , public ok::driver::BlockQueue
{
public:
    ok::driver::BlockGeometry geometry_value{2048, 512, true};

    ok::driver::BlockGeometry geometry() const override
    {
        ++storage_seam::geometry_reads;
        return geometry_value;
    }

    ok::Status flush() override
    {
        ++storage_seam::flushes;
        return storage_seam::flush_status;
    }

    ok::driver::BlockQueue* block_queue() override
    {
        return this;
    }

    ok::driver::BlockLimits limits() const override
    {
        return {4, 4096, true};
    }

    ok::Result<ok::u64> submit(ok::driver::BlockTransfer transfer) override
    {
        last_write = transfer.first_block;
        return transfer.fua ? 9 : 10;
    }

    ok::Result<bool> poll_tag(ok::u64 tag) override
    {
        return tag == 9;
    }

    ok::u64 last_read{}, last_write{};
    ok::u64 refuse_sector{~ok::u64{}};
    std::vector<char> contents{};

    ok::Status read_blocks(ok::u64 first, std::span<std::byte> out) override
    {
        if (first == refuse_sector)
        {
            refuse_sector = ~ok::u64{};
            return ok::Status::would_block();
        }
        last_read = first;
        std::memset(out.data(), 0, out.size());
        if (!contents.empty())
        {
            if (first > contents.size() / 512 || out.size() > contents.size() - first * 512)
            {
                return ok::Status::io_error();
            }
            std::memcpy(out.data(), contents.data() + first * 512, out.size());
        }
        return {};
    }

    ok::Status write_blocks(ok::u64 first, std::span<const std::byte>) override
    {
        last_write = first;
        return {};
    }
} disk, other_disk;

ok::fs::VirtualFileSystem vfs;
std::string console;
ok::Status transport_status{}, stop_status{};
unsigned transport_preflights{};
bool terminal_supported{true};
ok::Status terminal_status{};
unsigned terminal_fail_preflight{};
std::vector<ok::SystemPowerAction> terminal_support_actions, terminal_preflight_actions;

void reset()
{
    storage_seam::calls.clear();
    storage_seam::fail_call = 0;
    storage_seam::preflights = storage_seam::freezes = storage_seam::stops = storage_seam::reference_checks = 0;
    storage_seam::bad_seal = storage_seam::active_reader = storage_seam::bad_policy = false;
    storage_seam::published = true;
    console.clear();
    transport_status = stop_status = {};
    transport_preflights = 0;
    terminal_supported = true;
    terminal_status = {};
    terminal_fail_preflight = 0;
    terminal_support_actions.clear();
    terminal_preflight_actions.clear();
    disk.geometry_value = {2048, 512, true};
    vfs = {};
    journal_registry = {};
    journal_attachment = {1};
    run_attachment = {2};
    journal_vfs = &vfs;
    journal_device = &disk;
    journal_geometry = disk.geometry();
    journal_registration.emplace();
    raw_disk_published = false;
    storage_seam::capabilities = storage_seam::geometry_reads = storage_seam::inspections = 0;
    journal_borrowed_children = false;
    journal_constructed = journal_boot_complete = true;
    durable_root = false;
    durable_vfs = nullptr;
    durable_device = nullptr;
    durable_boot_complete = false;
    root_filesystem.reports = 0;
    root_filesystem.durable = root_filesystem.frozen = false;
    auto* common = ::new (journal_common_storage.data()) JournalRoot::CommonStorage{};
    ::new (journal_storage.data()) JournalRoot{*common};
    storage_shutdown_phase = StorageShutdownPhase::idle;
    storage_shutdown_ticket = {};
    storage_shutdown_failure = {};
}

ok::ShutdownTicket ticket(ok::SystemPowerAction action)
{
    return {&vfs, {&disk, 7, 1, 3}, 9, action};
}

ok::Status seal(ok::ShutdownTicket value)
{
    auto barrier = ok::user::NativeShutdownServices::barrier(value);
    return storage_seal(vfs, barrier);
}

void untouched()
{
    assert(storage_seam::calls.empty() && !storage_seam::freezes && !storage_seam::stops);
    assert(storage_shutdown_phase == StorageShutdownPhase::idle && storage_shutdown_ticket == ok::ShutdownTicket{});
}

void action_policy()
{
    using Action = ok::SystemPowerAction;
    using Code = ok::StatusCode;
    for (auto action : {Action::none, static_cast<Action>(255)})
    {
        reset();
        assert(storage_capability(vfs, action).code() == Code::invalid_argument);
        assert(storage_preflight(vfs, action).code() == Code::invalid_argument);
        untouched();
        assert(seal(ticket(action)).code() == Code::invalid_argument);
        untouched();
        assert(!transport_preflights && !storage_seam::preflights);
        assert(terminal_support_actions.empty() && terminal_preflight_actions.empty());
    }
}

void terminal_controls(ok::SystemPowerAction action)
{
    using Action = ok::SystemPowerAction;
    using Code = ok::StatusCode;
    reset();
    terminal_supported = false;
    assert(storage_preflight(vfs, action).code() == Code::unsupported);
    untouched();
    assert((terminal_support_actions == std::vector<Action>{action}));
    assert(terminal_preflight_actions.empty() && !transport_preflights && !storage_seam::preflights);
    assert(seal(ticket(action)).code() == Code::unsupported);
    untouched();
    assert((terminal_support_actions == std::vector<Action>{action, action}));
    assert(terminal_preflight_actions.empty() && !transport_preflights && !storage_seam::preflights);

    // Selected-backend refusal preserves the original status before any owner is latched.
    for (auto failure :
         {ok::Status::unsupported("selected terminal unavailable"),
          ok::Status::denied("selected terminal denied"),
          ok::Status::busy("selected terminal not ready")})
    {
        reset();
        terminal_status = failure;
        auto preflight = storage_preflight(vfs, action);
        assert(preflight.code() == failure.code() && preflight.message() == failure.message());
        untouched();
        auto refused = seal(ticket(action));
        assert(refused.code() == failure.code() && refused.message() == failure.message());
        untouched();
        assert((terminal_support_actions == std::vector<Action>{action, action}));
        assert(terminal_preflight_actions == terminal_support_actions);
        assert(!transport_preflights && !storage_seam::preflights);
        terminal_status = {};
        assert(seal(ticket(action)) && storage_shutdown_phase == StorageShutdownPhase::sealed);
    }

    // A changed second preflight after the latch fails sticky before detach or freeze.
    reset();
    terminal_fail_preflight = 2;
    const auto selected = ticket(action);
    auto first = seal(selected);
    assert(first.code() == Code::busy && first.message() == std::string_view("selected terminal preflight changed"));
    assert(storage_shutdown_phase == StorageShutdownPhase::failed && storage_shutdown_ticket == selected);
    assert((terminal_support_actions == std::vector<Action>{action, action}));
    assert(terminal_preflight_actions == terminal_support_actions);
    assert(storage_seam::calls.empty() && !storage_seam::preflights && !transport_preflights);
    assert(!storage_seam::freezes && !storage_seam::stops && console.empty());
    terminal_fail_preflight = 0;
    for (auto retry_action : {Action::halt, Action::reboot, Action::poweroff})
    {
        auto retry = seal(ticket(retry_action));
        assert(retry.code() == first.code() && retry.message() == first.message());
        auto preflight = storage_preflight(vfs, retry_action);
        assert(preflight.code() == first.code() && preflight.message() == first.message());
        assert((terminal_support_actions == std::vector<Action>{action, action}));
        assert(terminal_preflight_actions == terminal_support_actions);
        assert(storage_seam::calls.empty() && !storage_seam::preflights && !transport_preflights);
    }
}

void preflight_controls(ok::SystemPowerAction action)
{
    using Code = ok::StatusCode;
    reset();
    assert(storage_preflight(vfs, action));
    untouched();
    assert(transport_preflights == 1 && storage_seam::preflights == 1);
    assert((terminal_support_actions == std::vector<ok::SystemPowerAction>{action}));
    assert(terminal_preflight_actions == terminal_support_actions);
    for (unsigned fault = 0; fault < 31; ++fault)
    {
        reset();
        auto expected = Code::unsupported;
        if (fault == 0)
        {
            journal_constructed = false;
        }
        if (fault == 1)
        {
            journal_boot_complete = false;
        }
        if (fault == 2)
        {
            journal_vfs = nullptr;
        }
        if (fault == 3)
        {
            journal_device = nullptr;
        }
        if (fault == 4)
        {
            journal_attachment = {};
        }
        if (fault == 5)
        {
            run_attachment = {};
        }
        if (fault == 6)
        {
            vfs.selected_mode = ok::fs::FileSystemMode::archive;
        }
        if (fault == 7)
        {
            vfs.owned_status = ok::Status::denied("changed attachment");
            expected = Code::denied;
        }
        if (fault == 8)
        {
            storage_seam::bad_policy = true;
        }
        if (fault == 9)
        {
            storage_seam::published = false;
        }
        if (fault == 10)
        {
            original_journal_root().state.epoch = 0;
        }
        if (fault == 11)
        {
            storage_seam::active_reader = true;
            expected = Code::busy;
        }
        if (fault == 12)
        {
            journal_registry.inspect_status = ok::Status::denied("changed registration");
            expected = Code::denied;
        }
        if (fault == 13)
        {
            journal_registry.owner.identity++;
        }
        if (fault == 14)
        {
            journal_registry.owner.registration_generation++;
        }
        if (fault == 15)
        {
            journal_registry.owner.session_serial++;
        }
        if (fault == 16)
        {
            original_journal_root().buffer_state.first_sector = 1;
        }
        if (fault == 17)
        {
            original_journal_root().buffer_state.sectors--;
        }
        if (fault == 18)
        {
            journal_registry.owner.in_flight = 1;
            expected = Code::busy;
        }
        if (fault == 19)
        {
            original_journal_root().buffer_state.read_pins = 1;
            expected = Code::busy;
        }
        if (fault == 20)
        {
            original_journal_root().buffer_state.transaction_active = true;
            expected = Code::busy;
        }
        if (fault == 21)
        {
            disk.geometry_value.writable = false;
        }
        if (fault == 22)
        {
            disk.geometry_value.block_count--;
        }
        if (fault == 23)
        {
            transport_status = ok::Status::unsupported("unqualified transport or no FLUSH");
        }
        if (fault == 24)
        {
            vfs.selected_mode = ok::fs::FileSystemMode::ext4_read_write;
        }
        if (fault == 25)
        {
            journal_registry.owner.state = ok::block::DeviceState::failed;
        }
        if (fault == 26)
        {
            original_journal_root().buffer_state.state = ok::fs::MetadataOwnerState::failed;
        }
        if (fault == 27)
        {
            journal_registry.owner.pending_writes = 1;
            expected = Code::busy;
        }
        if (fault == 28)
        {
            original_journal_root().buffer_state.in_flight = 1;
            expected = Code::busy;
        }
        if (fault == 29)
        {
            disk.geometry_value.block_size = 4096;
        }
        if (fault == 30)
        {
            original_journal_root().state.status = storage_seam::failure;
        }
        assert(storage_preflight(vfs, action).code() == expected);
        untouched();
    }
}

void seal_controls(ok::SystemPowerAction action)
{
    using Code = ok::StatusCode;
    for (unsigned fault = 0; fault < 7; ++fault)
    {
        reset();
        auto invalid = ticket(action);
        if (fault == 0)
        {
            invalid.coordinator = nullptr;
        }
        if (fault == 1)
        {
            invalid.owner.runtime = nullptr;
        }
        if (fault == 2)
        {
            invalid.owner.incarnation = 0;
        }
        if (fault == 3)
        {
            invalid.owner.process = 2;
        }
        if (fault == 4)
        {
            invalid.owner.leader = 0;
        }
        if (fault == 5)
        {
            invalid.generation = 0;
        }
        if (fault == 6)
        {
            invalid.owner.process = 0;
        }
        assert(seal(invalid).code() == Code::denied);
        untouched();
        assert(terminal_support_actions.empty() && terminal_preflight_actions.empty());
    }
    reset();
    storage_shutdown_phase = StorageShutdownPhase::detaching_run;
    assert(seal(ticket(action)).code() == Code::busy && storage_seam::calls.empty());
    assert(storage_preflight(vfs, action).code() == Code::busy);
    reset();
    const auto selected = ticket(action);
    assert(seal(selected));
    assert((storage_seam::calls == std::vector<unsigned>{1, 2, 3, 1, 4, 5}));
    assert(storage_seam::freezes == 1 && storage_seam::stops == 1);
    assert((terminal_support_actions == std::vector<ok::SystemPowerAction>{action, action}));
    assert(terminal_preflight_actions == terminal_support_actions);
    assert(storage_shutdown_phase == StorageShutdownPhase::sealed && storage_shutdown_ticket == selected);
    assert(console == "OK_STORAGE_SHUTDOWN scope=provider state=clean_sealed platform=0\n");
    const auto calls = storage_seam::calls;
    assert(seal(selected) && calls == storage_seam::calls);
    assert((terminal_support_actions == std::vector<ok::SystemPowerAction>{action, action}));
    assert(terminal_preflight_actions == terminal_support_actions);
    for (unsigned field = 0; field < 7; ++field)
    {
        auto changed = selected;
        if (field == 0)
        {
            changed.action =
                action == ok::SystemPowerAction::halt ? ok::SystemPowerAction::reboot : ok::SystemPowerAction::halt;
        }
        if (field == 1)
        {
            changed.coordinator = &disk;
        }
        if (field == 2)
        {
            changed.owner.runtime = &vfs;
        }
        if (field == 3)
        {
            changed.owner.incarnation++;
        }
        if (field == 4)
        {
            changed.owner.process++;
        }
        if (field == 5)
        {
            changed.owner.leader++;
        }
        if (field == 6)
        {
            changed.generation++;
        }
        assert(seal(changed).code() == Code::denied && calls == storage_seam::calls);
    }
    assert(storage_preflight(vfs, action).code() == Code::busy);
    for (unsigned fault = 1; fault <= 9; ++fault)
    {
        reset();
        if (fault <= 6)
        {
            storage_seam::fail_call = fault;
        }
        if (fault == 7)
        {
            storage_seam::bad_seal = true;
        }
        if (fault == 8)
        {
            vfs.owned_status = storage_seam::failure;
        }
        if (fault == 9)
        {
            vfs.reference_status = ok::Status::busy("retained original reference");
        }
        auto first = seal(ticket(action));
        assert(!first && storage_shutdown_phase == StorageShutdownPhase::failed);
        assert(storage_shutdown_ticket == ticket(action) && console.empty());
        auto consumed = storage_seam::calls;
        storage_seam::fail_call = 0;
        storage_seam::bad_seal = false;
        vfs.owned_status = {};
        vfs.reference_status = {};
        auto second = seal(ticket(action));
        assert(second.code() == first.code() && second.message() == first.message() && storage_seam::calls == consumed);
        auto changed = ticket(action);
        changed.action =
            action == ok::SystemPowerAction::halt ? ok::SystemPowerAction::reboot : ok::SystemPowerAction::halt;
        auto cross = seal(changed);
        assert(cross.code() == first.code() && cross.message() == first.message() && storage_seam::calls == consumed);
        auto preflight = storage_preflight(vfs, action);
        assert(
            preflight.code() == first.code() && preflight.message() == first.message()
            && storage_seam::calls == consumed
        );
    }
}
} // namespace

extern "C" void ok_platform_console_write_char(char value)
{
    console += value;
}

// The published Virtio disk driver module, as modules/boot/driver_modules.cpp
// would hand it to the storage glue.
namespace
{
class BlockModule final : public os::drivers::BlockDriver
{
public:
    ok::driver::BlockDevice& device() override
    {
        return disk;
    }

    ok::Status shutdown_capability() const override
    {
        ++storage_seam::capabilities;
        return transport_status;
    }

    ok::Status preflight_shutdown() const override
    {
        ++transport_preflights;
        return transport_status;
    }

    ok::Status stop_shutdown() override
    {
        ++storage_seam::stops;
        if (auto status = storage_seam::step(5); !status)
        {
            return status;
        }
        return stop_status;
    }
} block_module;
} // namespace

namespace os::boot
{
ok::Status load_driver_module(std::string_view)
{
    return {};
}

ok::Status preload_driver_modules()
{
    return {};
}

ok::Result<drivers::BlockDriver*> acquire_block_driver()
{
    return &block_module;
}

drivers::BlockDriver* block_driver()
{
    return &block_module;
}

ok::Status unused_playback_status()
{
    return {};
}
} // namespace os::boot

namespace ok::arch
{
bool terminal_power_action_supported(SystemPowerAction action) noexcept
{
    terminal_support_actions.push_back(action);
    return terminal_supported;
}

Status preflight_terminal_power_action(SystemPowerAction action) noexcept
{
    terminal_preflight_actions.push_back(action);
    if (terminal_fail_preflight && terminal_preflight_actions.size() == terminal_fail_preflight)
    {
        return Status::busy("selected terminal preflight changed");
    }
    return terminal_status;
}

Status initialize_clock()
{
    return Status::unsupported("hosted no clock");
}

Status initialize_realtime()
{
    return Status::unsupported("hosted no realtime");
}

Result<time::RealtimeSample> realtime_sample()
{
    return Status::unsupported("hosted no realtime");
}

Result<time::MonotonicPoint> monotonic_sample()
{
    return Status::unsupported("hosted no clock");
}

Status set_realtime(time::EpochTime, time::MonotonicPoint)
{
    return Status::unsupported("hosted no realtime");
}
} // namespace ok::arch

// The durable root (a borrowed mount): detach /run, freeze_clean the root in
// place (commit, write-back, empty journal) and stop the device.
void durable_controls(ok::SystemPowerAction action)
{
    using Code = ok::StatusCode;
    const auto durable_reset = []
    {
        reset();
        journal_constructed = journal_boot_complete = false;
        journal_attachment = {};
        durable_root = true;
        durable_vfs = &vfs;
        durable_device = &disk;
        durable_geometry = disk.geometry();
        durable_boot_complete = true;
        vfs.selected_mode = ok::fs::FileSystemMode::ext4_read_write;
        root_filesystem.durable = true;
        root_filesystem.frozen = false;
    };
    durable_reset();
    storage_seam::geometry_reads = 0;
    transport_status = ok::Status::fault();
    assert(!storage_capability(vfs, action));
    transport_status = {};
    assert(storage_capability(vfs, action) && !storage_seam::geometry_reads && !transport_preflights);
    assert(!root_filesystem.reports);
    durable_device = &other_disk;
    assert(!storage_capability(vfs, action));
    durable_device = &disk;
    assert(storage_preflight(vfs, action));
    untouched();
    for (unsigned fault = 0; fault < 8; ++fault)
    {
        durable_reset();
        auto expected = Code::unsupported;
        if (fault == 0)
        {
            durable_boot_complete = false;
        }
        if (fault == 1)
        {
            durable_vfs = nullptr;
        }
        if (fault == 2)
        {
            run_attachment = {};
        }
        if (fault == 3)
        {
            vfs.selected_mode = ok::fs::FileSystemMode::ext4_journaled;
        }
        if (fault == 4)
        {
            root_filesystem.frozen = true;
        }
        if (fault == 5)
        {
            disk.geometry_value.block_count--;
        }
        if (fault == 6)
        {
            root_filesystem.durable = false;
        }
        if (fault == 7)
        {
            transport_status = ok::Status::unsupported("unqualified transport or no FLUSH");
        }
        assert(storage_preflight(vfs, action).code() == expected);
        untouched();
    }
    durable_reset();
    const auto selected = ticket(action);
    assert(seal(selected));
    assert((storage_seam::calls == std::vector<unsigned>{1, 2, 4, 5}));
    assert(storage_seam::freezes == 1 && storage_seam::stops == 1 && root_filesystem.frozen);
    assert(storage_shutdown_phase == StorageShutdownPhase::sealed);
    assert(
        console
        == "OK_STORAGE_SHUTDOWN scope=provider state=clean_sealed platform=0 writer=durable\n"
           "OK_RECOVERY_SHUTDOWN target=/target state=clean_sealed\n"
    );
    for (unsigned failing = 1; failing <= 4; ++failing)
    {
        durable_reset();
        storage_seam::fail_call = failing;
        assert(!seal(ticket(action)) && storage_shutdown_phase == StorageShutdownPhase::failed);
    }
    root_filesystem.durable = false;
}

void live_controls(ok::SystemPowerAction action)
{
    reset();
    run_attachment = {};
    assert(mount_runtime_directory(vfs) && vfs.borrowed == 3);
    assert(storage_capability(vfs, action).code() == ok::StatusCode::unsupported);
    assert(!storage_preflight(vfs, action) && !storage_seam::capabilities && !storage_seam::preflights);
    untouched();
    reset();
    storage_seam::active_reader = true;
    journal_registry.owner.in_flight = 1;
    original_journal_root().buffer_state.transaction_active = true;
    for (int i = 0; i < 2; ++i)
    {
        assert(storage_capability(vfs, action));
    }
    assert(
        storage_seam::capabilities == 2 && !transport_preflights && !storage_seam::inspections
        && !storage_seam::geometry_reads && !storage_seam::preflights
    );
    untouched();
    assert(!storage_preflight(vfs, action));
    storage_seam::active_reader = false;
    journal_registry.owner.in_flight = 0;
    original_journal_root().buffer_state.transaction_active = false;
    assert(storage_preflight(vfs, action));
    transport_status = ok::Status::unsupported("no FLUSH");
    assert(!storage_capability(vfs, action));
    transport_status = {};
    journal_device = &other_disk;
    const auto reads = storage_seam::geometry_reads;
    assert(!storage_capability(vfs, action));
    assert(!storage_preflight(vfs, action) && storage_seam::geometry_reads == reads);
    journal_device = &disk;
    journal_registration.reset();
    assert(!storage_capability(vfs, action));
    reset();
    journal_geometry.block_size = 4096;
    assert(!storage_capability(vfs, action));
}

void raw_size_limit()
{
    os::boot::RawDiskFileSystem volume;
    Disk large;
    constexpr auto sectors = (~ok::usize{0} >> 1) / volume.sector;
    large.geometry_value.block_count = sectors + 1;
    assert(!volume.attach(large) && !volume.device());
    large.geometry_value.block_count = sectors;
    assert(volume.attach(large));
    auto* file = volume.root().lookup("vda");
    const auto bytes = sectors * volume.sector;
    assert(file && file->metadata().size == bytes);
    std::array<std::byte, 2> data{};
    assert(!file->write(bytes - 1, data));
    assert(file->write(bytes - 513, data));
    assert(large.last_read == sectors - 1 && large.last_write == sectors - 2);
    auto tail = file->read(bytes - 1, 2);
    assert(tail && tail.value().size == 1 && large.last_read == sectors - 1);
}

void raw_controls()
{
    constexpr auto action = ok::SystemPowerAction::halt;
    reset();
    journal_constructed = false;
    assert(!storage_capability(vfs, action));
    static_assert(std::size(more_raw) + 1 == disks.entries.size());
    assert(publish_raw_disk(vfs, disk));
    assert(!raw_disk.attach(other_disk) && raw_disk.device() == &disk);
    auto* node = raw_disk.root().lookup("vda");
    std::array<std::byte, 512> data{};
    assert(node && node->write(0, data));
    storage_seam::geometry_reads = 0;
    ok::fs::VirtualFileSystem other;
    assert(!storage_capability(other, action));
    transport_status = ok::Status::fault();
    assert(!storage_capability(vfs, action));
    transport_status = {};
    assert(storage_capability(vfs, action) && raw_disk.dirty());
    assert(!storage_seam::flushes && !storage_seam::geometry_reads && !transport_preflights);
    untouched();
    for (auto failure : {ok::Status::unsupported(), ok::Status::io_error()})
    {
        storage_seam::flush_status = failure;
        assert(storage_preflight(vfs, action).code() == failure.code() && raw_disk.dirty());
    }
    storage_seam::flush_status = {};
    assert(storage_preflight(vfs, action) && !raw_disk.dirty() && storage_seam::flushes == 3);
    assert(node->write(0, data));
    assert(!seal(ticket(action)) && storage_seam::flushes == 3 && !storage_seam::stops);
    assert(!storage_capability(vfs, action));
    reset();
    raw_disk_published = true;
    assert(storage_preflight(vfs, action) && storage_seam::flushes == 4);
    assert(seal(ticket(action)) && storage_seam::flushes == 4 && storage_seam::stops == 1);
}

void selection(const char* file, unsigned sector)
{
    reset();
    std::ifstream input(file, std::ios::binary);
    other_disk.contents.assign(std::istreambuf_iterator<char>(input), {});
    assert(!other_disk.contents.empty());
    other_disk.geometry_value.block_count = other_disk.contents.size() / 512;
    disks = {};
    assert(disks.append({&disk, "vda", "virtio", 512}));
    assert(!disks.append({&other_disk, "vda", "nvme", sector}));
    assert(!disks.append({&disk, "alias", "ahci", 512}));
    assert(disks.append({&other_disk, "nvme40n7", "nvme", sector}));
    Super super{};
    bool fat{};
    other_disk.refuse_sector = 4098;
    assert(select_root(super, fat) && !fat && disks.selected == 1 && partition_number == 2);
    assert(disks.root->geometry().block_count == 8 && disks.root->read_blocks(2, super));
    assert(super[56] == std::byte{0x53} && super[57] == std::byte{0xef});
    assert(disks.root->write_blocks(6, super) && other_disk.last_write == 4096 + 6);
    assert(!disks.root->write_blocks(7, super) && !disks.root->read_blocks(~ok::u64{}, super));
    assert(other_disk.last_write == 4096 + 6 && disks.root->flush());
    auto* queue = disks.root->block_queue();
    assert(queue && queue->limits().depth == 4 && queue->limits().fua);
    using Kind = ok::driver::BlockTransfer::Kind;
    auto tag = queue->submit({Kind::write, 5, {}, super, true});
    assert(tag && other_disk.last_write == 4101 && queue->poll_tag(tag.value()).value());
    assert(!queue->submit({Kind::read, 7, super}) && !queue->submit({Kind::write, ~ok::u64{}, {}, super}));
    assert(queue->submit({Kind::flush}) && other_disk.last_write == 0);
    os::boot::media::collect();
    os::boot::media::publish(vfs, {});
    const auto& facts = os::boot::media::snapshots[1];
    assert(vfs.files_data.size() == sizeof(media_info) && facts.count == 2 && facts.number[1] == 2);
    assert(facts.start[1] == 4096 && facts.fs[1] == FS_EXT4 && (facts.flags & DISK_SYSTEM));
    assert(publish_inventory(vfs, {}) && vfs.files_path == "/run/disks");
    const std::string text(reinterpret_cast<const char*>(vfs.files_data.data()), vfs.files_data.size());
    assert(text == "vda 512 2048 0 0\nnvme40n7 " + std::to_string(sector) + " 8192 1 2\n");
    setup_disk inventory{};
    assert(os::boot::setup::describe(disks.entries[1], false, inventory));
    assert(
        inventory.logical == sector && inventory.count == 2 && inventory.writable && inventory.parts[1].first == 4096
    );
    assert(os::boot::setup::describe(disks.entries[1], true, inventory));
    assert(!inventory.writable && inventory.mounted && !inventory.count);
    auto* first = other_disk.contents.data() + 2048 * 512;
    auto* second = other_disk.contents.data() + 4096 * 512;
    std::memcpy(first + 1080, "\x53\xef", 2);
    std::memcpy(second, SETUP_SYSTEM, sizeof(SETUP_SYSTEM));
    assert(select_root(super, fat) && partition_number == 2);
    std::memcpy(first, SETUP_SYSTEM, sizeof(SETUP_SYSTEM));
    std::memcpy(first + 512, SETUP_ORDER, 8);
    first[520] = 1;
    assert(select_root(super, fat) && partition_number == 1);
    std::memcpy(second + 512, SETUP_ORDER, 8);
    second[520] = 2;
    other_disk.refuse_sector = 4097;
    assert(select_root(super, fat) && partition_number == 2);
    std::memcpy(second, SETUP_PENDING, sizeof(SETUP_PENDING));
    assert(select_root(super, fat) && partition_number == 1);
    std::memset(first + 1080, 0, 2);
    std::memset(second, 0, sizeof(SETUP_PENDING));
    if (sector == 4096)
    {
        for (const auto offset : {sector + 16, sector * 2 + 80})
        {
            other_disk.contents[offset] ^= 1;
            super = {};
            assert(select_root(super, fat) && partition_number == 2);
            assert(os::boot::setup::describe(disks.entries[1], false, inventory) && inventory.count == 2);
            auto& backup = other_disk.contents[other_disk.contents.size() - sector + 16];
            backup ^= 1;
            assert(select_root(super, fat) && disks.selected == 0 && !raw_candidates[1]);
            backup ^= 1;
            other_disk.contents[offset] ^= 1;
        }
    }
    else
    {
        std::memcpy(other_disk.contents.data() + 446 + 16 + 8, other_disk.contents.data() + 446 + 8, 4);
        super = {};
        assert(select_root(super, fat) && disks.selected == 0 && !raw_candidates[1]);
    }
    other_disk.contents.assign(4096, 0);
    other_disk.contents[1080] = 0x53;
    other_disk.contents[1081] = static_cast<char>(0xef);
    assert(select_root(super, fat) && disks.root == &other_disk && !partition_number);
    disk.contents = other_disk.contents;
    assert(select_root(super, fat) && disks.root == &disk);
    std::memcpy(disk.contents.data(), SETUP_PENDING, sizeof(SETUP_PENDING));
    assert(select_root(super, fat) && disks.root == &other_disk);
    assert(!os::boot::setup::select(super));
    std::memcpy(other_disk.contents.data(), SETUP_LIVE, sizeof(SETUP_LIVE));
    other_disk.contents[1116] = 4;
    assert(os::boot::setup::select(super) && disks.root == &other_disk);
    std::memcpy(disk.contents.data(), SETUP_LIVE, sizeof(SETUP_LIVE));
    assert(!os::boot::setup::select(super));
    disk.contents.clear();
    other_disk.contents.clear();
    disks = {};
}

void recovery_names()
{
    os::boot::RawDiskFileSystem a, b;
    assert(!a.attach(disk, "../bad"));
    assert(a.attach(disk, "nvme40n1") && b.attach(other_disk, "sata32p2", 3));
    a.next = &b;
    assert(!a.root().lookup("vda"));
    auto* first = a.root().lookup("nvme40n1");
    auto* second = a.root().lookup("sata32p2");
    assert(first && second && first != second);
    assert(first->metadata().attributes.inode != second->metadata().attributes.inode);
    auto listing = a.root().list({});
    assert(listing && listing.value().count == 2);
    std::array<std::byte, 512> sector{};
    assert(second->write(512, sector) && b.dirty() && !a.dirty() && other_disk.last_write == 1);
}

int main(int argc, char** argv)
{
    assert(argc == 3);
    selection(argv[1], 512);
    selection(argv[2], 4096);
    recovery_names();
    storage_seam::flushes = 0;
    raw_size_limit();
    raw_controls();
    action_policy();
    for (auto action : {ok::SystemPowerAction::halt, ok::SystemPowerAction::reboot, ok::SystemPowerAction::poweroff})
    {
        live_controls(action);
        terminal_controls(action);
        preflight_controls(action);
        seal_controls(action);
        durable_controls(action);
    }
    std::cout << "actual OS storage HALT/REBOOT/POWEROFF selected-terminal action, ownership, exact barrier, ordering "
                 "and sticky failure controls passed\n";
}
