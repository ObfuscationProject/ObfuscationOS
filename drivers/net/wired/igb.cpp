#include "module.hpp"

using Device = os::drivers::wired::Module<os::drivers::wired::Family::igb>;
OK_NATIVE_MODULE("igb", "1", Device::init, Device::exit);
