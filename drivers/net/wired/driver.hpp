#pragma once

#include <ok/core/fixed.hpp>
#include "../../module_interfaces.hpp"
#include "../../module_lifecycle.hpp"
#include "../../virtio/net_events.hpp"
#include "intel.hpp"
#include "interrupts.hpp"
#include "realtek.hpp"

#include <new>

namespace os::drivers::wired
{
// Only the network service gate touches the ledger. IRQ and timer callbacks
// may run on another CPU, and never retain a descriptor or a frame.
template <Family family, class Io = Registers, class Pci = pci::Function, class Routing = Route<Pci>>
class Driver final : public EthernetDriver
{
    static constexpr bool rtl = family == Family::rtl8168;
    using Hardware = std::conditional_t<rtl, Realtek<Io>, Intel<family, Io>>;
    static constexpr u64 hang = 5'000'000'000;
    static constexpr u64 interval = rtl ? 1'000'000 : 50'000'000;

public:
    Status probe(const NativeModuleContext& owner)
    {
        if (charged_ || pci_.pending_window())
        {
            return Status::busy();
        }
        owner_ = owner;
        stats_ = {};
        card_ = discover(pci_, [](Family value) { return value == family; });
        if (!card_)
        {
            return Status::not_found();
        }
        if (auto s = arch::initialize_clock(); !s)
        {
            return s;
        }
        if (auto s = route_.inspect(pci_); !s)
        {
            return s;
        }
        auto allocation = native_module_dma_allocate_coherent(owner, sizeof(Pool), Hardware::dma_mask);
        if (!allocation)
        {
            return allocation.status();
        }
        dma_ = allocation.value();
        charged_ = true;
        if (!Rings<family>::fits(dma_, Hardware::dma_mask))
        {
            return Status::overflow("NIC DMA range");
        }
        pool_ = new (dma_.cpu) Pool;
        if (auto s = pci_.configure_bars(); !s)
        {
            return s;
        }
        const u8 bar = card_->registers();
        hw_.io.base = pci_.bar(bar);
        bar_low_ = pci_.config32(16 + 4 * bar);
        if (!hw_.io.base || pci_.bar_size(bar) < Hardware::extent || !hw_.supported(*card_))
        {
            return Status::unsupported("unsupported NIC register map or revision");
        }
        if (auto s = hw_.reset(*card_); !s)
        {
            if (auto disabled = pci_.disable_bus_master(); !disabled)
            {
                return disabled;
            }
            return s;
        }
        auto address = hw_.address();
        if (!address)
        {
            return address.status();
        }
        mac_ = address.value();
        if (mac_ == Mac{} || (mac_[0] & 1))
        {
            return Status::unsupported("invalid NIC station address");
        }
        prepared_ = true;
        return {};
    }

    Status start() override
    {
        if (!prepared_ || touched_)
        {
            return Status::busy();
        }
        return begin();
    }

    Status stop() override
    {
        if (!touched_)
        {
            return Status::not_initialized();
        }
        auto status = halt();
        if (status)
        {
            report();
        }
        return status;
    }

    Status release()
    {
        if (active_)
        {
            return Status::busy("NIC still active");
        }
        if (touched_)
        {
            if (auto s = halt(); !s)
            {
                return s;
            }
        }
        prepared_ = false;
        if (auto s = pci_.restore_window(); !s)
        {
            return s;
        }
        if (charged_)
        {
            if (auto s = native_module_dma_free_coherent(dma_); !s)
            {
                return s;
            }
            charged_ = false;
            dma_ = {};
            pool_ = nullptr;
        }
        return {};
    }

    Status try_transmit(std::span<const std::byte> frame) override
    {
        if (!active_)
        {
            return Status::not_initialized();
        }
        if (frame.size() < 14 || frame.size() > max_frame)
        {
            return Status::invalid_argument();
        }
        if (!carrier_ || !hw_.link())
        {
            return Status::would_block();
        }
        return rings_.submit(hw_, frame);
    }

    Status transmit(std::span<const std::byte> frame) override
    {
        auto now = hw_.io.now();
        if (!now)
        {
            return now.status();
        }
        if (auto s = try_transmit(frame); !s)
        {
            return s;
        }
        auto resets = stats_.resets;
        auto errors = stats_.tx_errors;
        for (u32 spin = 0; spin < (1u << 24); ++spin)
        {
            auto result = poll_transmit(tx_credit);
            if (!result)
            {
                return result.status();
            }
            if (stats_.resets != resets)
            {
                return Status::io_error("transmit reset");
            }
            if (!rings_.pending())
            {
                return stats_.tx_errors == errors ? Status{} : Status::io_error();
            }
            auto current = hw_.io.now();
            if (!current || current.value() - now.value() >= hang)
            {
                break;
            }
            hw_.io.pause();
        }
        if (auto s = recover(); !s)
        {
            return s;
        }
        return Status::io_error("transmit timeout");
    }

    usize transmit_credit() const override
    {
        return active_ && carrier_ ? rings_.credit() : 0;
    }

    Result<usize> poll_transmit(usize budget) override
    {
        if (!active_)
        {
            return Status::not_initialized();
        }
        if (!budget || budget > tx_credit)
        {
            return Status::invalid_argument();
        }
        auto now = service();
        if (!now)
        {
            return now.status();
        }
        auto result = rings_.reap(budget, stats_);
        if (result && (!rings_.pending() || result.value() || !watching_))
        {
            watching_ = rings_.pending() != 0;
            since_ = now.value();
            return result;
        }
        if (result && now.value() - since_ < hang)
        {
            return result;
        }
        if (auto s = recover(); !s)
        {
            return s;
        }
        return usize{0}; // A reset abandoned outstanding frames, it did not complete them.
    }

    Result<usize> receive(std::span<std::byte> frame) override
    {
        if (!active_)
        {
            return Status::not_initialized();
        }
        if (auto now = service(); !now)
        {
            return now.status();
        }
        auto result = rings_.receive(hw_, frame, stats_);
        if (result.status().code() != StatusCode::fault)
        {
            return result;
        }
        if (auto s = recover(); !s)
        {
            return s;
        }
        return Status::not_found();
    }

    Mac mac() const override
    {
        return mac_;
    }

    bool active() const override
    {
        return active_;
    }

    const Statistics& statistics() const
    {
        return stats_;
    }

    Status shutdown_capability() const override
    {
        return {};
    }

    Status shutdown_transmit_idle(usize& pending) override
    {
        pending = rings_.pending();
        if (!active_)
        {
            return Status::not_initialized();
        }
        auto reaped = rings_.reap(tx_credit, stats_);
        pending = rings_.pending();
        return reaped.status();
    }

    Status shutdown_preflight() const override
    {
        if (!prepared_)
        {
            return charged_ ? Status::fault("NIC rollback pending") : Status{};
        }
        if (active_ != touched_ || !owns_window() || (pci_.config32(4) & 6) != (active_ ? 6u : 2u))
        {
            return Status::unsupported("NIC owner changed");
        }
        if (active_)
        {
            for (usize i = 0; i < rings_.pending(); ++i)
            {
                if (rings_.completion(i) == Completion::corrupt)
                {
                    return Status::fault("invalid NIC completion");
                }
            }
        }
        return {};
    }

private:
    bool owns_window() const
    {
        const auto offset = 16 + 4 * card_->registers();
        return pci_.pending_window() && pci_.vendor() == card_->vendor && pci_.device() == card_->device
               && (pci_.config32(4) & 2) && pci_.config32(offset) == bar_low_
               && (!(bar_low_ & 4) || !pci_.config32(offset + 4));
    }

    static void interrupt_handler(void* context, interrupt::IrqLine)
    {
        auto& self = *static_cast<Driver*>(context);
        auto mode = static_cast<Mode>(self.mode_.load(std::memory_order_acquire));
        if (mode == Mode::poll || !self.hw_.acknowledge(mode))
        {
            return;
        }
        if constexpr (rtl)
        {
            self.moderate_.store(1, std::memory_order_release);
        }
        self.events_.post();
    }

    Status bind()
    {
        if (irq_.bound() || !interrupt::platform_irqs_started())
        {
            return {};
        }
        if (auto s = route_.attach(pci_, irq_, family == Family::igb || card_->chip == Chip::l); !s)
        {
            return s;
        }
        if (irq_.bound())
        {
            mode_.store(static_cast<u32>(route_.mode()), std::memory_order_release);
            hw_.enable(route_.mode());
            events_.publish();
        }
        return {};
    }

    void set_carrier(bool up)
    {
        if (up == carrier_)
        {
            return;
        }
        carrier_ = up;
        ++stats_.link_changes;
        native_module_log(owner_, up ? "OK_WIRED link=up" : "OK_WIRED link=down");
    }

    Result<u64> service()
    {
        auto now = hw_.io.now();
        if (!now)
        {
            return now.status();
        }
        if (auto s = bind(); !s)
        {
            return s;
        }
        set_carrier(hw_.link());
        if (!deadline_ || now.value() >= deadline_)
        {
            deadline_ = now.value() + interval;
            native_module_timer_arm(owner_, timer_, deadline_);
            if constexpr (rtl)
            {
                if (moderate_.load(std::memory_order_acquire))
                {
                    moderate_.store(0, std::memory_order_release);
                    hw_.enable(route_.mode());
                }
            }
        }
        return now.value();
    }

    Status begin()
    {
        if (!owns_window())
        {
            return Status::fault("NIC mapping changed");
        }
        touched_ = true;
        carrier_ = false;
        rings_.initialize(*pool_, dma_.bus);
        auto s = hw_.configure(*card_, mac_, dma_.bus);
        if (s)
        {
            s = pci_.command(0x406);
        }
        if (s)
        {
            s = service().status();
        }
        if (!s)
        {
            auto stopped = halt();
            return stopped ? s : stopped;
        }
        active_ = true;
        return {};
    }

    Status halt()
    {
        active_ = false;
        native_module_timer_cancel(timer_);
        deadline_ = 0;
        if (!owns_window())
        {
            return Status::fault("NIC mapping changed");
        }
        hw_.mask();
        if (auto s = route_.detach(pci_, irq_); !s)
        {
            if (auto disabled = pci_.disable_bus_master(); !disabled)
            {
                return disabled;
            }
            return s;
        }
        mode_.store(0, std::memory_order_release);
        moderate_.store(0, std::memory_order_release);
        events_.clear();
        auto reset = hw_.reset(*card_);
        if (!reset)
        {
            if (auto disabled = pci_.disable_bus_master(); !disabled)
            {
                return disabled;
            }
            return reset;
        }
        if (auto s = pci_.command(0x402); !s)
        {
            return s;
        }
        arch::dma_barrier();
        stats_.discarded += rings_.pending();
        carrier_ = watching_ = touched_ = false;
        return {};
    }

    Status recover()
    {
        if (auto s = halt(); !s)
        {
            return s;
        }
        ++stats_.resets;
        native_module_log(owner_, "OK_WIRED reset=watchdog-or-descriptor");
        return begin();
    }

    void report() const
    {
        FixedString<160> line;
        auto field = [&](std::string_view name, u64 count)
        {
            line.append(name);
            char digits[10];
            usize i = sizeof(digits);
            u32 value = static_cast<u32>(count);
            do
            {
                digits[--i] = static_cast<char>('0' + value % 10);
                value /= 10;
            } while (value);
            line.append({digits + i, sizeof(digits) - i});
        };
        field("OK_WIRED tx=", stats_.transmitted);
        field(" rx=", stats_.received);
        field(" tx_errors=", stats_.tx_errors);
        field(" rx_errors=", stats_.rx_errors);
        field(" discarded=", stats_.discarded);
        field(" resets=", stats_.resets);
        native_module_log(owner_, line.view());
    }

    NativeModuleContext owner_{};
    const Card* card_{};
    Pci pci_{};
    Hardware hw_{};
    Routing route_{};
    interrupt::DeviceIrq<interrupt::DeviceWait::transmit> irq_{*this, interrupt_handler};
    std::atomic<u32> mode_{}, moderate_{};
    net_detail::NetworkEvents events_{};
    KernelTimer timer_{[](KernelTimer*) { interrupt::post_event(interrupt::EventSource::network); }};
    Statistics stats_{};
    Rings<family> rings_{};
    DmaCoherentBuffer dma_{};
    Pool* pool_{};
    u64 since_{}, deadline_{};
    Mac mac_{};
    u32 bar_low_{};
    bool charged_{}, prepared_{}, active_{}, touched_{}, watching_{};
};
} // namespace os::drivers::wired
