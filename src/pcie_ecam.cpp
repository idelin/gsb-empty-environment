#include "pcie_ecam.hpp"

extern "C" const char* pcie_ecam_library_version() noexcept
{
    return pcie::libraryVersion();
}
