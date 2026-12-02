#pragma once

#include "ffa_verify/builder.hpp"
#include "ffa_verify/descriptor.hpp"
#include "ffa_verify/error.hpp"
#include "ffa_verify/registry.hpp"

namespace ffa_verify {

// Library version. The wire parser implements the FF-A v1.1 memory
// transaction descriptor subset described in the project README.
inline constexpr int kLibraryMajorVersion = 1;
inline constexpr int kLibraryMinorVersion = 0;
inline constexpr int kLibraryPatchVersion = 0;

}  // namespace ffa_verify
