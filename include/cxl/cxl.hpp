// SPDX-License-Identifier: MIT
//
// Umbrella header for the CXL 3.0 HDM decoder / memory tiering library.
// Include this to get the whole header-only library.
#ifndef CXL_CXL_HPP
#define CXL_CXL_HPP

#include "cxl/decoder.hpp"
#include "cxl/engine.hpp"
#include "cxl/interleave.hpp"
#include "cxl/types.hpp"

namespace cxl {

// Version of the embeddable CXL HDM decoder library.
constexpr u32 kVersionMajor = 1;
constexpr u32 kVersionMinor = 0;
constexpr u32 kVersionPatch = 0;

// Defined by the compiled library (src/cxl_core.cpp).  Not available when the
// library is used in header-only mode.
const char* library_version() noexcept;

}  // namespace cxl

#endif  // CXL_CXL_HPP
