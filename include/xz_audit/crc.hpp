// Built-in integrity primitives required by the .xz container audits:
//   - IEEE CRC-32 (polynomial 0xEDB88320 reflected, as used by xz headers
//     and the Index/Stream/Block-Header CRC fields).
//   - CRC-64-ECMA-182 / CRC-64-XZ (reflected polynomial 0xC96C5795D7870F42).
//
// Both are pure standard C++17 with no external dependencies.
#pragma once

#include <cstddef>
#include <cstdint>

namespace xz_audit {

// One-shot IEEE CRC-32 of [data, data+len), returned in the same finalized
// form as zlib's crc32() and the CRC values stored in .xz fields
// (little-endian on disk).
std::uint32_t crc32_ieee(const std::uint8_t *data, std::size_t len);

// One-shot CRC-64-ECMA (the check type 4 used by .xz Block Checks).
// Known test vector: crc64_ecma("123456789", 9) == 0x995DC9BBDF1939FA.
std::uint64_t crc64_ecma(const std::uint8_t *data, std::size_t len);

// Streaming CRC-32. Usage:
//   Crc32 crc; crc.update(p, n); uint32_t value = crc.finish();
class Crc32 {
public:
    Crc32() { reset(); }

    void reset() noexcept { register_ = 0xFFFFFFFFu; }
    void update(const std::uint8_t *data, std::size_t len) noexcept;
    std::uint32_t finish() const noexcept { return register_ ^ 0xFFFFFFFFu; }

private:
    std::uint32_t register_;
};

// Streaming CRC-64-ECMA.
class Crc64 {
public:
    Crc64() { reset(); }

    void reset() noexcept { register_ = 0xFFFFFFFFFFFFFFFFULL; }
    void update(const std::uint8_t *data, std::size_t len) noexcept;
    std::uint64_t finish() const noexcept { return register_ ^ 0xFFFFFFFFFFFFFFFFULL; }

private:
    std::uint64_t register_;
};

} // namespace xz_audit
