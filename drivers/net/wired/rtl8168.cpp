#include "module.hpp"

using Device = os::drivers::wired::Module<os::drivers::wired::Family::rtl8168>;
OK_NATIVE_MODULE("rtl8168", "1", Device::init, Device::exit);
