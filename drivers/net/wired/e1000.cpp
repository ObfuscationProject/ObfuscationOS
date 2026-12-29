#include "module.hpp"

using Device = os::drivers::wired::Module<os::drivers::wired::Family::e1000>;
OK_NATIVE_MODULE("e1000", "1", Device::init, Device::exit);
