#pragma once

#include "exr_sample_builder.hpp"
#include "test_framework.hpp"

#include <cstdint>
#include <iostream>
#include <vector>

namespace ogtest {

inline void patchU8(std::vector<std::uint8_t>& buffer, std::size_t offset,
                     std::uint8_t value) {
    buffer[offset] = value;
}

inline void patchU32(std::vector<std::uint8_t>& buffer, std::size_t offset,
                     std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        buffer[offset + i] =
            static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

inline void patchI32(std::vector<std::uint8_t>& buffer, std::size_t offset,
                     std::int32_t value) {
    patchU32(buffer, offset, static_cast<std::uint32_t>(value));
}

inline void patchU64(std::vector<std::uint8_t>& buffer, std::size_t offset,
                     std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        buffer[offset + i] =
            static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

inline openexr_guard::Report scanBytes(
    const std::vector<std::uint8_t>& buffer,
    const openexr_guard::Config& config = openexr_guard::Config{}) {
    return openexr_guard::scanBytes(buffer.data(), buffer.size(), config);
}

/// Assert a report contains no errors and no warnings (canonical valid files).
inline void expectClean(const openexr_guard::Report& report) {
    if (!report.accepted() || report.hasWarnings()) {
        std::cerr << report.text();
    }
    OG_CHECK(report.accepted());
    OG_CHECK_EQ(report.warningCount(), 0u);
    OG_CHECK_EQ(report.errorCount(), 0u);
}

} // namespace ogtest
