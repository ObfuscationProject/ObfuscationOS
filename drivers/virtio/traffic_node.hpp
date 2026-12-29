#pragma once

#include <ok/core/module_files.hpp>
#include "traffic.hpp"

namespace os::drivers
{
template <Traffic& counter>
class TrafficNode final : public ok::ModuleFileOperations
{
    ok::ModuleCharRegion* region{};

public:
    void publish(const ok::NativeModuleContext& context, std::string_view name)
    {
        if (auto node = ok::native_module_register_chrdev(context, 0, 0, 1, name, *this, nullptr))
        {
            region = node.value();
            if (!ok::native_module_chrdev_add_node(context, region, 0, name, 0444))
            {
                static_cast<void>(remove(context));
            }
        }
    }

    ok::Status remove(const ok::NativeModuleContext& context)
    {
        if (region)
        {
            if (auto status = ok::native_module_unregister_chrdev(context, region); !status)
            {
                return status;
            }
            region = nullptr;
        }
        return {};
    }

    void release(ok::ModuleFile&) override
    {
    }

    ok::i64 read(
        ok::ModuleFile&,
        const ok::ModuleCall& call,
        ok::uptr destination,
        ok::usize size,
        ok::u64& position
    ) override
    {
        ok::u64 value;
        if (position || !size)
        {
            return 0;
        }
        if (size < sizeof(value))
        {
            return -22;
        }
        if (!counter.snapshot(value))
        {
            return -11;
        }
        if (!ok::native_module_copy_to_user(call, destination, &value, sizeof(value)))
        {
            return -14;
        }
        position += sizeof(value);
        return sizeof(value);
    }
};
} // namespace os::drivers
