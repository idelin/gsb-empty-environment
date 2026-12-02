#pragma once

#include "mvcc/xid.hpp"

#include <cstdint>

namespace mvcc {

// Cached hint bits stored in a tuple header.  The visibility predicate uses
// them as fast authoritative hints; the transaction resolver is the fallback
// for headers without hints.
enum class TupleHint : std::uint32_t {
  None = 0,
  XminCommitted = std::uint32_t{1} << 0,
  XminRolledBack = std::uint32_t{1} << 1,
  XmaxCommitted = std::uint32_t{1} << 2,
  XmaxRolledBack = std::uint32_t{1} << 3,
  Frozen = std::uint32_t{1} << 4,
  HotUpdated = std::uint32_t{1} << 5,
  HotOnly = std::uint32_t{1} << 6,
};

constexpr TupleHint operator|(TupleHint lhs, TupleHint rhs) noexcept {
  return static_cast<TupleHint>(static_cast<std::uint32_t>(lhs) |
                               static_cast<std::uint32_t>(rhs));
}

constexpr TupleHint operator&(TupleHint lhs, TupleHint rhs) noexcept {
  return static_cast<TupleHint>(static_cast<std::uint32_t>(lhs) &
                               static_cast<std::uint32_t>(rhs));
}

constexpr TupleHint operator^(TupleHint lhs, TupleHint rhs) noexcept {
  return static_cast<TupleHint>(static_cast<std::uint32_t>(lhs) ^
                               static_cast<std::uint32_t>(rhs));
}

constexpr TupleHint operator~(TupleHint hint) noexcept {
  return static_cast<TupleHint>(
      ~static_cast<std::uint32_t>(hint) &
      static_cast<std::uint32_t>(0x7Fu));
}

constexpr TupleHint& operator|=(TupleHint& lhs, TupleHint rhs) noexcept {
  lhs = lhs | rhs;
  return lhs;
}

constexpr TupleHint& operator&=(TupleHint& lhs, TupleHint rhs) noexcept {
  lhs = lhs & rhs;
  return lhs;
}

constexpr bool has_hint(TupleHint flags, TupleHint bit) noexcept {
  return (static_cast<std::uint32_t>(flags) &
          static_cast<std::uint32_t>(bit)) != 0;
}

constexpr TupleHint clear_hint(TupleHint flags, TupleHint bit) noexcept {
  return flags & ~bit;
}

// On-disk/in-memory tuple header.
//
// cid is the command number that inserted this version (cmin).
// xmax_cid is the command number that deleted or updated this version
// (cmax).  Command IDs order operations inside one top-level transaction.
struct TupleHeader {
  Xid xmin = InvalidXid;
  Xid xmax = InvalidXid;
  CommandId cid = 0;
  CommandId xmax_cid = 0;
  TupleHint hints = TupleHint::None;

  bool has_delete_xmax() const noexcept { return xmax != InvalidXid; }
};

}  // namespace mvcc
