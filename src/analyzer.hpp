#ifndef HEIF_GUARD_ANALYZER_HPP
#define HEIF_GUARD_ANALYZER_HPP

#include "heif_guard/heif_guard.hpp"

#include <cstddef>
#include <cstdint>

namespace heif_guard::detail {

// Runs the full structural + semantic detection pipeline over a buffer.
Report analyze_buffer(const std::uint8_t* data, std::size_t size,
                      const Limits& limits);

} // namespace heif_guard::detail

#endif // HEIF_GUARD_ANALYZER_HPP
