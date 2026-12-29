#include "ahci.hpp"

#include "module.hpp"

namespace
{
using namespace os::drivers::storage;

ok::Status init(ok::NativeModuleContext& context)
{
    return load<Ahci<>>(context);
}
} // namespace

OK_NATIVE_MODULE("ahci", "1", init, nullptr);
