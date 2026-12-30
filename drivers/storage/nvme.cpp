#include "nvme.hpp"

#include "module.hpp"

namespace
{
using namespace os::drivers::storage;

ok::Status init(ok::NativeModuleContext& context)
{
    return load<Nvme<>>(context);
}
} // namespace

OK_NATIVE_MODULE("nvme", "1", init, nullptr);
