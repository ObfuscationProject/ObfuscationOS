#pragma once
#include <ok/core/module_services.hpp>
#include "../pci/config.hpp"
#include "io.hpp"

#include <new>

namespace os::drivers::virtio
{
// A charged queue also pins the module image on failed init. Only release
// after reset, even when publication never succeeded.
template <class Queue>
class DmaQueue
{
public:
    ok::Status allocate(const ok::NativeModuleContext& context)
    {
        if (buffer_.cpu)
        {
            return ok::Status::busy("Virtio queue still allocated");
        }
        auto memory = ok::native_module_dma_allocate_coherent(context, sizeof(Queue), ok::native_module_dma_mask(64));
        if (!memory)
        {
            return memory.status();
        }
        buffer_ = memory.value();
        new (buffer_.cpu) Queue{};
        return ok::Status::success();
    }

    // Charge before the first PCI write. A failed restore must keep its owner.
    template <class Bus, class Discover>
    ok::Status claim(const ok::NativeModuleContext& context, Bus& bus, Discover discover)
    {
        if (auto status = allocate(context); !status)
        {
            return status;
        }
        auto result = discover();
        if (!result && !pci::pending(bus))
        {
            if (auto status = release(); !status)
            {
                return status;
            }
        }
        return result;
    }

    template <class Bus>
    ok::Status restore(Bus& bus)
    {
        if (auto status = pci::rollback_probe(bus); !status)
        {
            return status.status();
        }
        virtio::barrier();
        return release();
    }

    Queue& operator*() const
    {
        return *operator->();
    }

    explicit operator bool() const
    {
        return buffer_.cpu != nullptr;
    }

    Queue* operator->() const
    {
        return static_cast<Queue*>(buffer_.cpu);
    }

    ok::u64 address(const void* field) const
    {
        return buffer_.bus + (reinterpret_cast<ok::uptr>(field) - reinterpret_cast<ok::uptr>(buffer_.cpu));
    }

    ok::Status release()
    {
        if (!buffer_.cpu)
        {
            return ok::Status::success();
        }
        auto status = ok::native_module_dma_free_coherent(buffer_);
        if (status)
        {
            buffer_ = {};
        }
        return status;
    }

private:
    ok::DmaCoherentBuffer buffer_{};
};
} // namespace os::drivers::virtio
