#pragma once

#include <ok/arch/pci_config.hpp>

#include <cstdlib>

// Inactive and MMIO-only models must never reach PCI configuration.
namespace ok::arch
{
u32 pci_config_read(PciFunction, u16)
{
    std::abort();
}

void pci_config_write(PciFunction, u16, u32)
{
    std::abort();
}

void pci_config_update(PciFunction, u16, u32, u32)
{
    std::abort();
}
} // namespace ok::arch
