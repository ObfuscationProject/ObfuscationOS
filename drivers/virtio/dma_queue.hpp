#pragma once
#include <ok/core/module_services.hpp>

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
