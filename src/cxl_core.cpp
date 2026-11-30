// SPDX-License-Identifier: MIT
//
// Compiled library surface.  The bulk of the library is header-only; this
// translation unit provides a linkable object for projects that prefer to link
// a static library and exposes a small ABI-stable version query.
#include "cxl/cxl.hpp"

namespace cxl {
namespace {

const char kVersionString[] = "1.0.0";

}  // namespace

const char* library_version() noexcept { return kVersionString; }

}  // namespace cxl
