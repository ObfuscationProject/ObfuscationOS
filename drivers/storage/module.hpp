#pragma once
#include "common.hpp"

namespace os::drivers::storage
{
// All disks of a transport share one publication and one shutdown vote.
template <class Controller>
class Module final : public DiskDriver
{
public:
    Status probe(const NativeModuleContext& context)
    {
        while (controllers_ < max_controllers && count_ < disk_limit)
        {
            auto& controller = controllers[controllers_];
            auto& io = controller.io;
            io.context = context;
            // Configured functions keep INTx disabled until the first request.
            auto status = io.pci.find_class(1, Controller::subclass, Controller::interface, 0);
            if (!status)
            {
                if (status.code() != StatusCode::not_found)
                {
                    return status;
                }
                break;
            }
            if (auto clock = arch::initialize_clock(); !clock)
            {
                return clock;
            }
            ++controllers_;
            if (auto configured = io.pci.configure_bars(); !configured)
            {
                return configured;
            }
            io.base = io.pci.bar(Controller::bar);
            if (!io.base)
            {
                return Status::unsupported("storage BAR missing");
            }
            saved_[controllers_ - 1] = io.pci.config32(0x10 + 4 * Controller::bar);
            if (auto ready = controller.initialize(io.pci.bar_size(Controller::bar)); !ready)
            {
                return ready;
            }
            for (usize i = 0; i < controller.count && count_ < disk_limit; ++i)
            {
                disks_[count_] = volumes_[count_].attach(controller, controller.media[i]);
                ++count_;
            }
        }
        if (!count_)
        {
            return Status::not_found("no usable disks");
        }
        return native_module_publish_device(
            context,
            ModuleDeviceClass::block,
            Controller::name,
            disks_interface,
            static_cast<DiskDriver*>(this)
        );
    }

    Status rollback()
    {
        Status result{};
        for (usize i = controllers_; i; --i)
        {
            auto& controller = controllers[i - 1];
            auto& pci = controller.io.pci;
            auto status = controller.halt(false);
            if (!status)
            {
                static_cast<void>(pci.disable_bus_master());
            }
            else
            {
                if (pci.pending_window())
                {
                    status = pci.disable();
                    if (status)
                    {
                        status = pci.restore_window();
                    }
                }
                if (status)
                {
                    status = controller.release();
                }
            }
            if (!status)
            {
                result = status;
            }
        }
        return result;
    }

    Status activate(u32 online) override
    {
        if constexpr (requires(Controller& c) { c.activate(online); })
        {
            for (usize i = 0; i < controllers_; ++i)
            {
                if (auto status = controllers[i].activate(online); !status)
                {
                    return status;
                }
            }
        }
        return {};
    }

    std::span<const Disk> disks() const override
    {
        return {disks_, count_};
    }

    Status shutdown_capability() override
    {
        return check(true, false);
    }

    Status preflight_shutdown() override
    {
        return check(false, false);
    }

    Status stop_shutdown() override
    {
        return check(false, true);
    }

private:
    Status check(bool quick, bool stop)
    {
        Status result{};
        for (usize i = 0; i < controllers_; ++i)
        {
            auto& controller = controllers[i];
            auto& pci = controller.io.pci;
            // An unplugged controller reads as all ones, and has nothing to stop.
            if (!quick && pci.config32(8) == ~u32{})
            {
                continue;
            }
            auto status = controller.io.locked(
                [&]() -> Status
                {
                    if (!quick
                        && (pci.config32(0x10 + 4 * Controller::bar) != saved_[i]
                            || ((saved_[i] & 4) && pci.config32(0x14 + 4 * Controller::bar))
                            || (pci.config32(4) & 6) != 6
                            || (pci.config32(8) >> 8)
                                   != (0x10000u | (u32{Controller::subclass} << 8) | Controller::interface)))
                    {
                        return Status::fault("storage PCI ownership changed");
                    }
                    if (!stop && !controller.idle())
                    {
                        return Status::busy("storage controller unavailable");
                    }
                    if (stop)
                    {
                        if (auto halted = controller.halt(true); !halted)
                        {
                            static_cast<void>(pci.disable_bus_master());
                            return halted;
                        }
                        return pci.disable();
                    }
                    return {};
                },
                quick
            );
            if (!status && result)
            {
                result = status;
            }
        }
        return result;
    }

    static constexpr usize max_controllers = 4;
    Controller controllers[max_controllers]{};
    u32 saved_[max_controllers]{};
    Volume<Controller> volumes_[disk_limit]{};
    Disk disks_[disk_limit]{};
    usize count_{}, controllers_{};
};

template <class Controller>
Status load(NativeModuleContext& context)
{
    using Owner = Module<Controller>;
    alignas(Owner) static std::byte storage[sizeof(Owner)];
    auto* owner = new (storage) Owner{};
    // Storage must remain live until after the filesystem seal.
    static constexpr auto shutdown = +[](ModuleShutdownPhase phase) -> Status
    {
        if (phase != ModuleShutdownPhase::stop && !std::launder(reinterpret_cast<Owner*>(storage))->disks().size())
        {
            return Status::unsupported("storage owner unavailable");
        }
        return {};
    };
    return DriverModule<shutdown>::template load<StartupCharge::provisional>(
        context,
        [&] { return owner->probe(context); },
        [&] { return owner->rollback(); }
    );
}
} // namespace os::drivers::storage
