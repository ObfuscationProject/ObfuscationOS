#include "module.hpp"

using Device = os::drivers::wired::Module<os::drivers::wired::Family::e1000e>;
OK_NATIVE_MODULE("e1000e", "1", Device::init, Device::exit);
