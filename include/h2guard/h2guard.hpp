#pragma once

#include "h2guard/connection_guard.hpp"
#include "h2guard/header_validation.hpp"
#include "h2guard/hpack_decoder.hpp"
#include "h2guard/rapid_reset.hpp"
#include "h2guard/types.hpp"

// h2guard is a header-only C++17 HTTP/2 and HPACK verification library.
// Include this header and link no additional library; all implementation is inline.
namespace h2guard {}
