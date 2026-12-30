#pragma once
#include <ok/core/module_files.hpp>

#include <cstring>

namespace ok
{
Result<ModuleCharRegion*> native_module_register_chrdev(
    const NativeModuleContext&,
    u32,
    u32,
    u32,
    std::string_view,
    ModuleFileOperations&,
    void*
)
{
    return Status::unsupported("model");
}

Status native_module_chrdev_add_node(const NativeModuleContext&, ModuleCharRegion*, u32, std::string_view, u32)
{
    return Status::success();
}

Status native_module_unregister_chrdev(const NativeModuleContext&, ModuleCharRegion*)
{
    return Status::success();
}

Status native_module_copy_to_user(const ModuleCall&, uptr address, const void* source, usize size)
{
    std::memcpy(reinterpret_cast<void*>(address), source, size);
    return Status::success();
}

} // namespace ok
