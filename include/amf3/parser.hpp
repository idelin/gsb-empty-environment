#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "amf3/options.hpp"
#include "amf3/value.hpp"

namespace amf3 {

// Decode one AMF3 value from a contiguous byte buffer.
// Throws Amf3Error (with ErrorCode and byte offset) on any policy or format
// violation.  The returned Value owns shared storage for composite children;
// legal reference reuse produces a sharing DAG, never a cycle.
Value parse(const std::uint8_t* data, std::size_t size,
            const ParseOptions& options = {});

// Convenience overloads.
Value parse(const std::vector<std::uint8_t>& buffer,
            const ParseOptions& options = {});
Value parse(std::string_view bytes, const ParseOptions& options = {});

// Non-throwing variant: returns ParseOutcome with ok=false and a populated
// ErrorInfo instead of throwing.
ParseOutcome parseSafe(const std::uint8_t* data, std::size_t size,
                       const ParseOptions& options = {});
ParseOutcome parseSafe(const std::vector<std::uint8_t>& buffer,
                       const ParseOptions& options = {});
ParseOutcome parseSafe(std::string_view bytes, const ParseOptions& options = {});

// Returns a short human-readable diagnostic for an error code.
const char* errorMessage(ErrorCode code) noexcept;

}  // namespace amf3
