// SPDX-License-Identifier: MIT
//
// Basic types, error codes and small helpers shared by the CXL HDM decoder
// model.  The library is header-only and has no external dependencies.
#ifndef CXL_TYPES_HPP
#define CXL_TYPES_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace cxl {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i64 = std::int64_t;

// HDM decoder Base/Size granularity required by CXL 3.0: 256 MiB.
inline constexpr u64 kDecoderAlign = 256ull * 1024ull * 1024ull;

// Interleave granularity (IG) values defined by CXL 3.0 section 8.2.4.20.
enum class Granularity : u32 {
  B256 = 256,
  B512 = 512,
  KiB1 = 1024,
  KiB2 = 2048,
  KiB4 = 4096,
  KiB8 = 8192,
  KiB16 = 16384,
};

// Interleave ways (IW) values defined by CXL 3.0 section 8.2.4.20.
enum class Ways : u32 {
  W1 = 1,
  W2 = 2,
  W3 = 3,
  W4 = 4,
  W6 = 6,
  W8 = 8,
  W12 = 12,
  W16 = 16,
};

enum class Errc : u16 {
  Ok = 0,
  InvalidGranularity,
  InvalidInterleaveWays,
  UnalignedBase,
  UnalignedSize,
  ZeroSize,
  SizeOverflow,
  TargetCountMismatch,
  DuplicateTarget,
  InvalidTarget,
  NotProgrammed,
  NotCommitted,
  AlreadyCommitted,
  AlreadyProgrammed,
  Locked,
  CommitOrderViolation,
  UncommitOrderViolation,
  Overlap,
  NoDecoder,
  OutOfWindow,
  DeviceAbsent,
  DpaSkipViolation,
  InvalidTopology,
  NotFound,
  CommitInjectedFailure,
  RolledBack,
};

inline const char* to_string(Errc e) noexcept {
  switch (e) {
    case Errc::Ok: return "Ok";
    case Errc::InvalidGranularity: return "InvalidGranularity";
    case Errc::InvalidInterleaveWays: return "InvalidInterleaveWays";
    case Errc::UnalignedBase: return "UnalignedBase";
    case Errc::UnalignedSize: return "UnalignedSize";
    case Errc::ZeroSize: return "ZeroSize";
    case Errc::SizeOverflow: return "SizeOverflow";
    case Errc::TargetCountMismatch: return "TargetCountMismatch";
    case Errc::DuplicateTarget: return "DuplicateTarget";
    case Errc::InvalidTarget: return "InvalidTarget";
    case Errc::NotProgrammed: return "NotProgrammed";
    case Errc::NotCommitted: return "NotCommitted";
    case Errc::AlreadyCommitted: return "AlreadyCommitted";
    case Errc::AlreadyProgrammed: return "AlreadyProgrammed";
    case Errc::Locked: return "Locked";
    case Errc::CommitOrderViolation: return "CommitOrderViolation";
    case Errc::UncommitOrderViolation: return "UncommitOrderViolation";
    case Errc::Overlap: return "Overlap";
    case Errc::NoDecoder: return "NoDecoder";
    case Errc::OutOfWindow: return "OutOfWindow";
    case Errc::DeviceAbsent: return "DeviceAbsent";
    case Errc::DpaSkipViolation: return "DpaSkipViolation";
    case Errc::InvalidTopology: return "InvalidTopology";
    case Errc::NotFound: return "NotFound";
    case Errc::CommitInjectedFailure: return "CommitInjectedFailure";
    case Errc::RolledBack: return "RolledBack";
  }
  return "Unknown";
}

// Non-throwing status object.  `detail` is optional human readable context.
struct Status {
  Errc code = Errc::Ok;
  std::string detail;

  Status() = default;
  explicit Status(Errc c) : code(c) {}
  Status(Errc c, std::string d) : code(c), detail(std::move(d)) {}

  bool ok() const noexcept { return code == Errc::Ok; }
  explicit operator bool() const noexcept { return ok(); }

  static Status success() noexcept { return Status(Errc::Ok); }
  static Status fail(Errc c, std::string d = {}) { return Status(c, std::move(d)); }
};

// Value-or-error result.  T is required to be default constructible.
template <class T>
struct Result {
  Errc code = Errc::Ok;
  T value{};

  bool ok() const noexcept { return code == Errc::Ok; }
  explicit operator bool() const noexcept { return ok(); }

  static Result success(T v) {
    Result r;
    r.code = Errc::Ok;
    r.value = std::move(v);
    return r;
  }
  static Result failure(Errc c) {
    Result r;
    r.code = c;
    return r;
  }
};

// ---------------------------------------------------------------------------
// Address helpers
// ---------------------------------------------------------------------------

constexpr bool is_power_of_two(u64 v) noexcept { return v != 0 && (v & (v - 1)) == 0; }

constexpr u32 ctz(u64 v) noexcept {
  u32 n = 0;
  while (n < 64 && ((v >> n) & 1ull) == 0) {
    ++n;
  }
  return n;
}

constexpr bool is_aligned(u64 v, u64 a) noexcept { return a != 0 && (v % a) == 0; }

constexpr u64 div_ceil(u64 a, u64 b) noexcept { return b == 0 ? 0 : (a / b + ((a % b) != 0 ? 1ull : 0ull)); }

inline bool valid_granularity(u32 ig) noexcept {
  switch (ig) {
    case 256u:
    case 512u:
    case 1024u:
    case 2048u:
    case 4096u:
    case 8192u:
    case 16384u:
      return true;
    default:
      return false;
  }
}

inline bool valid_ways(u32 iw) noexcept {
  switch (iw) {
    case 1u:
    case 2u:
    case 3u:
    case 4u:
    case 6u:
    case 8u:
    case 12u:
    case 16u:
      return true;
    default:
      return false;
  }
}

inline bool is_pow2_ways(u32 iw) noexcept { return is_power_of_two(iw); }

}  // namespace cxl

#endif  // CXL_TYPES_HPP
