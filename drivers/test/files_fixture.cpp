// Native module "files-fixture": a test character device for the module
// files gate (scripts/test_module_files.py, docs/DRIVER_MODULES.md). It is
// built with the driver modules on every profile but staged only in the
// module-files fixture image, whose boot glue alone loads it (after the
// driver modules); no product image carries or loads it.
//
// It exercises the kernel's module file exports (ObfuscationKernel
// docs/modules/module-files.md) from real user processes in a booted guest:
//
//   - a character device on a dynamic major (never 226, which a DRM driver
//     takes) with the node /dev/okfixture/files0 and per-open state;
//   - ioctls that copy from and to the caller (a bad pointer is -EFAULT),
//     create an anonymous file and install it in the caller, get a file back
//     from a descriptor (fget), and copy out the module's counters;
//   - read, which returns -EAGAIN while empty so the kernel parks a blocking
//     reader, and poll; an ioctl arms a delayed work item that fills the
//     open's buffer and calls native_module_file_wake from a worker task, so
//     the module, not the caller, wakes the reader;
//   - driver-backed mappings (GPU plan row 15) when the kernel header
//     provides them (OK_MODULE_FILE_MAPPINGS): a two-page buffer object at a
//     fake offset, pages supplied on fault, an evict request that zaps every
//     process's translations and rewrites the pattern;
//   - signals (OK_MODULE_FILE_SIGNALS): an ioctl that waits interruptibly in
//     place for a per-open completion a work item gives (-ERESTARTSYS when a
//     signal ends it, which the kernel restarts or turns into EINTR), and an
//     interruptible lock of a mutex another work item holds (-EINTR, as
//     Linux's mutex_lock_interruptible).
//
// The request layouts are in files_fixture.h. Counters are 32-bit atomics
// (every profile has them); the module holds no lock across a user copy.

#include "drivers/test/files_fixture.h"

#include <ok/core/module_abi.hpp>
#include <ok/core/module_services.hpp>
#include <ok/uapi/syscall.h>

#include <new>

namespace
{
using namespace ok;

constexpr i64 e_bad_descriptor = -9;
constexpr i64 e_again = -11;
constexpr i64 e_fault = -14;
constexpr i64 e_busy = -16;
constexpr i64 e_no_device = -19;
constexpr i64 e_invalid = -22;
constexpr i64 e_no_tty = -25;
constexpr i64 e_interrupted = -4;

NativeModuleContext module_context{};
ModuleCharRegion* region{};
ModuleWorkQueue* queue{};
ModuleWorkQueue* hold_queue{}; // Mutex holds run apart from wakes and completions.
ok_files_fixture_counts counters{};
u32 anon_token = OK_FILES_FIXTURE_ANON_TOKEN;

void count(u32& counter)
{
    __atomic_fetch_add(&counter, 1U, __ATOMIC_RELAXED);
}

u32 load(const u32& value)
{
    return __atomic_load_n(&value, __ATOMIC_ACQUIRE);
}

// One open of the device node. The delayed work item is the first member so
// the worker's item pointer leads back to the open.
struct OpenState
{
    DelayedWork work{};
    ModuleFile* file{nullptr};
    u32 readable{0};                    // 1 while the wake byte waits to be read.
    u32 armed{0};                       // 1 from ARM_WAKE until the work item ran.
    ok_files_fixture_scratch scratch{}; // What write and read saw (positioned and vector I/O).
#if defined(OK_MODULE_FILE_SIGNALS)
    // A second delayed item, first member of its own record, completes `done`.
    struct Completer
    {
        DelayedWork work{};
        OpenState* state{nullptr};
    } completer{};

    Completion done{};
    u32 completing{0}; // 1 from ARM_COMPLETE until the work item ran.
#endif
};

static_assert(__builtin_offsetof(OpenState, work) == 0);

#if defined(OK_MODULE_FILE_SIGNALS)
void complete_work(WorkItem* item)
{
    auto* state = reinterpret_cast<OpenState::Completer*>(item)->state;
    __atomic_store_n(&state->completing, 0U, __ATOMIC_RELEASE);
    native_module_complete(state->done);
}

// The module's mutex and the item that holds it for a while.
KernelMutex shared_mutex{};

struct Hold
{
    WorkItem work{};
    u64 milliseconds{0};
} hold{};

u32 holding{0}; // 1 from HOLD_MUTEX until the item unlocked.

void hold_work(WorkItem*)
{
    if (!native_module_mutex_lock(shared_mutex))
    {
        return;
    }
    __atomic_store_n(&counters.held, 1U, __ATOMIC_RELEASE);
    static_cast<void>(native_module_msleep(hold.milliseconds));
    __atomic_store_n(&counters.held, 0U, __ATOMIC_RELEASE);
    static_cast<void>(native_module_mutex_unlock(shared_mutex));
    __atomic_store_n(&holding, 0U, __ATOMIC_RELEASE);
}

void uncount(u32& counter)
{
    __atomic_fetch_sub(&counter, 1U, __ATOMIC_RELAXED);
}
#endif

void wake_work(WorkItem* item)
{
    // WorkItem is DelayedWork's first member and DelayedWork OpenState's.
    auto* state = reinterpret_cast<OpenState*>(item);
    __atomic_store_n(&state->readable, 1U, __ATOMIC_RELEASE);
    __atomic_store_n(&state->armed, 0U, __ATOMIC_RELEASE);
    count(counters.wakes);
    native_module_file_wake(state->file);
}

class Anonymous final : public ModuleFileOperations
{
public:
    void release(ModuleFile&) override
    {
        count(counters.anon_releases);
    }

    i64 ioctl(ModuleFile& file, const ModuleCall&, u32 command, uptr) override
    {
        if (command != OK_FILES_FIXTURE_ANON_VALUE)
        {
            return e_no_tty;
        }
        return static_cast<i64>(*static_cast<const u32*>(file.private_data));
    }
};

Anonymous anonymous;

#if defined(OK_MODULE_FILE_MAPPINGS)
// The buffer object user processes map: two runs of two module pages. An
// evict "moves" the buffer as TTM does: under the object's mutex it zaps
// every mapping, writes the next generation's pattern into the other run and
// makes that run current, so a translation that survived the zap on any CPU
// would show the previous generation. A fault takes the same mutex to pick
// the current run (the reservation lock of a DRM driver).
struct BufferObject
{
    memory::PhysicalFrame runs[2]{};
    u32 current{0};
    u32 generation{0};
    KernelMutex lock{};
};

BufferObject buffer;

volatile u8* current_bytes()
{
    return reinterpret_cast<volatile u8*>(buffer.runs[__atomic_load_n(&buffer.current, __ATOMIC_ACQUIRE)].address);
}

void write_pattern(u32 run, u32 generation)
{
    auto* bytes = reinterpret_cast<volatile u8*>(buffer.runs[run].address);
    for (u32 page = 0; page < OK_FILES_FIXTURE_MAP_PAGES; ++page)
    {
        for (u32 offset = 0; offset < OK_FILES_FIXTURE_PAGE; ++offset)
        {
            bytes[page * OK_FILES_FIXTURE_PAGE + offset] = ok_files_fixture_pattern(generation, page, offset);
        }
    }
}
#endif

class Device final : public ModuleFileOperations
{
public:
    Status open(ModuleFile& file, const ModuleCall&) override
    {
        auto memory = native_module_allocate(module_context, sizeof(OpenState));
        if (!memory)
        {
            return memory.status();
        }
        auto* state = new (memory.value()) OpenState{};
        state->file = &file;
#if defined(OK_MODULE_FILE_SIGNALS)
        state->completer.state = state;
#endif
        file.private_data = state;
        count(counters.opens);
        return Status::success();
    }

    void release(ModuleFile& file) override
    {
        auto* state = static_cast<OpenState*>(file.private_data);
        if (state)
        {
            // A pending wake must not run after the open is gone.
            static_cast<void>(native_module_cancel_delayed_work_sync(state->work));
#if defined(OK_MODULE_FILE_SIGNALS)
            static_cast<void>(native_module_cancel_delayed_work_sync(state->completer.work));
#endif
            state->~OpenState();
            static_cast<void>(native_module_free(module_context, state, sizeof(OpenState)));
            file.private_data = nullptr;
        }
        count(counters.releases);
    }

    i64 ioctl(ModuleFile& file, const ModuleCall& call, u32 command, uptr argument) override
    {
        count(counters.ioctls);
        auto* state = static_cast<OpenState*>(file.private_data);
        switch (command)
        {
            case OK_FILES_FIXTURE_ECHO:
            {
                ok_files_fixture_echo echo{};
                if (!native_module_copy_from_user(call, &echo, argument, sizeof(echo)))
                {
                    return e_fault;
                }
                echo.result = echo.value * 3U + 1U;
                echo.pid = call.pid;
                echo.tid = call.tid;
                echo.personality = (call.flags & module_call_linux) ? 1U : 0U;
                return native_module_copy_to_user(call, argument, &echo, sizeof(echo)) ? 0 : e_fault;
            }
            case OK_FILES_FIXTURE_MAKE_ANON:
            {
                auto created =
                    native_module_anon_file_create(module_context, anonymous, &anon_token, OK_O_RDWR, "[okfixture]");
                if (!created)
                {
                    return -24; // EMFILE: the kernel's file table is full.
                }
                count(counters.anon_creates);
                auto fd = native_module_file_install(call, created.value(), (argument & 1U) ? OK_O_CLOEXEC : 0U);
                // The descriptor holds its own reference; drop the module's. On an
                // install failure this is the last reference and releases the file.
                static_cast<void>(native_module_file_put(created.value()));
                return fd ? static_cast<i64>(fd.value()) : -24;
            }
            case OK_FILES_FIXTURE_CHECK_ANON:
            {
                auto got = native_module_file_get(call, static_cast<i32>(argument), nullptr);
                if (!got)
                {
                    return got.status().code() == StatusCode::invalid_argument ? e_invalid : e_bad_descriptor;
                }
                const bool ours = got.value()->operations == &anonymous
                                  && *static_cast<const u32*>(got.value()->private_data) == OK_FILES_FIXTURE_ANON_TOKEN;
                if (!native_module_file_put(got.value()))
                {
                    return e_invalid;
                }
                return ours ? 1 : 0;
            }
            case OK_FILES_FIXTURE_ARM_WAKE:
            {
                if (argument < 1 || argument > 10000)
                {
                    return e_invalid;
                }
                if (__atomic_exchange_n(&state->armed, 1U, __ATOMIC_ACQ_REL))
                {
                    return e_busy;
                }
                state->work.work.function = &wake_work;
                if (!native_module_queue_delayed_work(
                        module_context,
                        queue,
                        state->work,
                        static_cast<u64>(argument) * 1000000ULL
                    ))
                {
                    __atomic_store_n(&state->armed, 0U, __ATOMIC_RELEASE);
                    return e_busy;
                }
                return 0;
            }
            case OK_FILES_FIXTURE_SCRATCH:
            {
                auto* state = static_cast<OpenState*>(file.private_data);
                return native_module_copy_to_user(call, argument, &state->scratch, sizeof(state->scratch)) ? 0
                                                                                                           : e_fault;
            }
            case OK_FILES_FIXTURE_COUNTS:
            {
                ok_files_fixture_counts copy{};
                const u32* source = &counters.opens;
                u32* target = &copy.opens;
                for (usize i = 0; i < sizeof(copy) / sizeof(u32); ++i)
                {
                    target[i] = load(source[i]);
                }
                return native_module_copy_to_user(call, argument, &copy, sizeof(copy)) ? 0 : e_fault;
            }
#if defined(OK_MODULE_FILE_MAPPINGS)
            case OK_FILES_FIXTURE_MAP_INFO:
            {
                const ok_files_fixture_map_info info{
                    OK_FILES_FIXTURE_MAP_OFFSET,
                    OK_FILES_FIXTURE_MAP_PAGES,
                    load(buffer.generation)
                };
                return native_module_copy_to_user(call, argument, &info, sizeof(info)) ? 0 : e_fault;
            }
            case OK_FILES_FIXTURE_MAP_PEEK:
            {
                ok_files_fixture_peek peek{};
                if (!native_module_copy_from_user(call, &peek, argument, sizeof(peek)))
                {
                    return e_fault;
                }
                if (peek.page >= OK_FILES_FIXTURE_MAP_PAGES || peek.offset >= OK_FILES_FIXTURE_PAGE)
                {
                    return e_invalid;
                }
                if (!native_module_mutex_lock(buffer.lock))
                {
                    return e_invalid;
                }
                const u8 byte = current_bytes()[peek.page * OK_FILES_FIXTURE_PAGE + peek.offset];
                static_cast<void>(native_module_mutex_unlock(buffer.lock));
                return byte;
            }
            case OK_FILES_FIXTURE_EVICT:
            {
                // Zap first, then move: no process may keep seeing the old run.
                if (!native_module_mutex_lock(buffer.lock))
                {
                    return e_invalid;
                }
                if (!native_module_unmap_mapping_range(module_context, &buffer, 0, 0))
                {
                    static_cast<void>(native_module_mutex_unlock(buffer.lock));
                    return e_invalid;
                }
                count(counters.evictions);
                const u32 next = load(buffer.generation) + 1U;
                const u32 other = 1U - load(buffer.current);
                // The next generation's pattern (stores to the old run are not kept).
                write_pattern(other, next);
                __atomic_store_n(&buffer.current, other, __ATOMIC_RELEASE);
                __atomic_store_n(&buffer.generation, next, __ATOMIC_RELEASE);
                static_cast<void>(native_module_mutex_unlock(buffer.lock));
                return static_cast<i64>(next);
            }
#else
            case OK_FILES_FIXTURE_MAP_INFO:
            case OK_FILES_FIXTURE_MAP_PEEK:
            case OK_FILES_FIXTURE_EVICT:
                return e_no_device;
#endif
#if defined(OK_MODULE_FILE_SIGNALS)
            case OK_FILES_FIXTURE_ARM_COMPLETE:
            {
                if (argument < 1 || argument > 10000)
                {
                    return e_invalid;
                }
                if (__atomic_exchange_n(&state->completing, 1U, __ATOMIC_ACQ_REL))
                {
                    return e_busy;
                }
                state->completer.work.work.function = &complete_work;
                if (!native_module_queue_delayed_work(
                        module_context,
                        queue,
                        state->completer.work,
                        static_cast<u64>(argument) * 1000000ULL
                    ))
                {
                    __atomic_store_n(&state->completing, 0U, __ATOMIC_RELEASE);
                    return e_busy;
                }
                return 0;
            }
            case OK_FILES_FIXTURE_WAIT_COMPLETE:
            case OK_FILES_FIXTURE_LOCK_MUTEX:
            {
                // In place: a signal the caller must take ends the wait; the
                // kernel restarts -ERESTARTSYS under SA_RESTART, else EINTR.
                const bool locking = command == OK_FILES_FIXTURE_LOCK_MUTEX;
                count(counters.waits);
                count(counters.waiting);
                const auto status =
                    locking ? native_module_mutex_lock(shared_mutex, sched::WaitMode::interruptible)
                            : native_module_wait_for_completion(state->done, sched::WaitMode::interruptible);
                uncount(counters.waiting);
                if (status)
                {
                    if (locking)
                    {
                        static_cast<void>(native_module_mutex_unlock(shared_mutex));
                    }
                    return 0;
                }
                if (status.code() != StatusCode::interrupted)
                {
                    return e_invalid;
                }
                count(counters.interrupted);
                return locking ? e_interrupted : module_restart_syscall;
            }
            case OK_FILES_FIXTURE_HOLD_MUTEX:
            {
                if (argument < 1 || argument > 10000)
                {
                    return e_invalid;
                }
                if (__atomic_exchange_n(&holding, 1U, __ATOMIC_ACQ_REL))
                {
                    return e_busy;
                }
                hold.milliseconds = argument;
                hold.work.function = &hold_work;
                if (!native_module_queue_work(hold_queue, hold.work))
                {
                    __atomic_store_n(&holding, 0U, __ATOMIC_RELEASE);
                    return e_busy;
                }
                return 0;
            }
#endif
            default:
                return e_no_tty;
        }
    }

    i64 write(ModuleFile& file, const ModuleCall& call, uptr source, usize size, u64& position) override
    {
        auto* state = static_cast<OpenState*>(file.private_data);
        const usize at = static_cast<usize>(position % sizeof(state->scratch.data));
        const usize count = size < sizeof(state->scratch.data) - at ? size : sizeof(state->scratch.data) - at;
        if (count && !native_module_copy_from_user(call, state->scratch.data + at, source, count))
        {
            return e_fault;
        }
        state->scratch.last_write_position = position;
        ++state->scratch.writes;
        return static_cast<i64>(count);
    }

    i64 read(ModuleFile& file, const ModuleCall& call, uptr destination, usize size, u64& position) override
    {
        auto* state = static_cast<OpenState*>(file.private_data);
        state->scratch.last_read_position = position;
        if (!size)
        {
            return 0;
        }
        if (!__atomic_exchange_n(&state->readable, 0U, __ATOMIC_ACQ_REL))
        {
            count(counters.eagain);
            return e_again; // The kernel parks a blocking reader until wake_work.
        }
        const u8 byte = OK_FILES_FIXTURE_WAKE_BYTE;
        if (!native_module_copy_to_user(call, destination, &byte, 1))
        {
            return e_fault;
        }
        count(counters.reads);
        return 1;
    }

    u32 poll(ModuleFile& file, const ModuleCall*) override
    {
        count(counters.polls);
        const auto* state = static_cast<const OpenState*>(file.private_data);
        return (load(state->readable) ? module_poll_in : 0U) | module_poll_out;
    }

#if defined(OK_MODULE_FILE_MAPPINGS)
    i64 mmap(ModuleFile&, const ModuleCall&, const ModuleMapRequest& request, ModuleMapping& mapping) override
    {
        if (!(request.flags & OK_MAP_SHARED))
        {
            return e_invalid;
        }
        if (request.offset < OK_FILES_FIXTURE_MAP_OFFSET || request.offset % OK_FILES_FIXTURE_PAGE)
        {
            return e_invalid;
        }
        const u64 first = (request.offset - OK_FILES_FIXTURE_MAP_OFFSET) / OK_FILES_FIXTURE_PAGE;
        const u64 pages = (request.length + OK_FILES_FIXTURE_PAGE - 1) / OK_FILES_FIXTURE_PAGE;
        if (!pages || first >= OK_FILES_FIXTURE_MAP_PAGES || pages > OK_FILES_FIXTURE_MAP_PAGES - first)
        {
            return e_invalid;
        }
        mapping.object = &buffer;
        mapping.first_page = first;
        count(counters.mmaps);
        return 0;
    }

    i64 fault(ModuleFile&, void* object, u64 page, ModuleFault& result) override
    {
        if (object != &buffer || page >= OK_FILES_FIXTURE_MAP_PAGES)
        {
            return e_fault;
        }
        if (!native_module_mutex_lock(buffer.lock))
        {
            return e_fault;
        }
        // The run's head for page 0; the tail frame's own handle otherwise.
        auto frame = native_module_page_of(
            reinterpret_cast<uptr>(current_bytes()) + static_cast<uptr>(page) * OK_FILES_FIXTURE_PAGE
        );
        static_cast<void>(native_module_mutex_unlock(buffer.lock));
        if (!frame)
        {
            return e_fault;
        }
        result.frame = frame.value();
        result.attribute = MappingAttribute::cached;
        count(counters.faults);
        return 0;
    }

    void map_open(ModuleFile&, void*) override
    {
        count(counters.map_opens);
    }

    void map_close(ModuleFile&, void*) override
    {
        count(counters.map_closes);
    }
#endif
};

Device device;

Status teardown()
{
    if (region)
    {
        if (auto status = native_module_unregister_chrdev(module_context, region); !status)
        {
            return status;
        }
        region = nullptr;
    }
    if (queue)
    {
        if (auto status = native_module_workqueue_destroy(module_context, queue); !status)
        {
            return status;
        }
        queue = nullptr;
    }
    if (hold_queue)
    {
        if (auto status = native_module_workqueue_destroy(module_context, hold_queue); !status)
        {
            return status;
        }
        hold_queue = nullptr;
    }
#if defined(OK_MODULE_FILE_MAPPINGS)
    for (auto& run : buffer.runs)
    {
        if (run.address)
        {
            if (auto status = native_module_put_pages(run); !status)
            {
                return status;
            }
            run = {};
        }
    }
#endif
    return Status::success();
}

Status init(NativeModuleContext& context)
{
    module_context = context;
#if defined(OK_MODULE_FILE_MAPPINGS)
    counters.mmap_built = 1;
    for (auto& run : buffer.runs)
    {
        auto pages = native_module_allocate_pages(context, 1);
        if (!pages)
        {
            static_cast<void>(teardown());
            return pages.status();
        }
        run = pages.value();
    }
    write_pattern(0, 0);
#endif
    auto created = native_module_workqueue_create(context, "okfixture-files", WorkQueueKind::ordered, 1);
    if (!created)
    {
        static_cast<void>(teardown());
        return created.status();
    }
    queue = created.value();
#if defined(OK_MODULE_FILE_SIGNALS)
    counters.signals_built = 1;
    auto holds = native_module_workqueue_create(context, "okfixture-hold", WorkQueueKind::ordered, 1);
    if (!holds)
    {
        static_cast<void>(teardown());
        return holds.status();
    }
    hold_queue = holds.value();
#endif
    // Major 0: a free dynamic major (254 down to 234), never 226.
    auto registered = native_module_register_chrdev(context, 0, 0, 1, "okfixture", device, nullptr);
    if (!registered)
    {
        static_cast<void>(teardown());
        return registered.status();
    }
    region = registered.value();
    if (auto status = native_module_chrdev_add_node(context, region, 0, "okfixture/files0", 0666); !status)
    {
        static_cast<void>(teardown());
        return status;
    }
    return Status::success();
}

Status exit(NativeModuleContext&)
{
    return teardown();
}
} // namespace

OK_NATIVE_MODULE("files-fixture", "1", init, exit);
