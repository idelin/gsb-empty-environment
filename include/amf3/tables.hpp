#pragma once

#include "amf3/error.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace amf3 {

/// String reference table. Every non-empty inline string is interned in wire
/// order; empty strings are always inline and never indexed.
class StringTable {
public:
  std::uint32_t intern(std::string value) {
    const std::uint32_t index = static_cast<std::uint32_t>(entries_.size());
    entries_.push_back(std::move(value));
    return index;
  }

  [[nodiscard]] const std::string& at(std::uint32_t index) const {
    return entries_[index];
  }

  [[nodiscard]] bool contains(std::uint32_t index) const noexcept {
    return index < entries_.size();
  }

  [[nodiscard]] std::uint32_t size() const noexcept {
    return static_cast<std::uint32_t>(entries_.size());
  }

  void clear() noexcept { entries_.clear(); }

private:
  std::vector<std::string> entries_;
};

/// Resolved trait description. Names are stored as indices into StringTable to
/// avoid duplicating the UTF-8 bytes of class/property names.
struct TraitsInfo {
  std::uint32_t class_name_index = kNoIndex;  ///< kNoIndex for anonymous ""
  std::vector<std::uint32_t> member_name_indices;
  bool dynamic = false;
  bool externalizable = false;
};

class TraitTable {
public:
  std::uint32_t append(TraitsInfo traits) {
    const std::uint32_t index = static_cast<std::uint32_t>(entries_.size());
    entries_.push_back(std::move(traits));
    return index;
  }

  [[nodiscard]] const TraitsInfo& at(std::uint32_t index) const {
    return entries_[index];
  }

  [[nodiscard]] bool contains(std::uint32_t index) const noexcept {
    return index < entries_.size();
  }

  [[nodiscard]] std::uint32_t size() const noexcept {
    return static_cast<std::uint32_t>(entries_.size());
  }

  void clear() noexcept { entries_.clear(); }

private:
  std::vector<TraitsInfo> entries_;
};

/// Compact record of one inline-defined complex value in the shared object
/// reference table. The payload itself is owned by the active Visitor/DOM;
/// this table tracks identity order and the definition offset for diagnostics.
struct ObjectRecord {
  std::uint8_t marker = 0;  ///< Marker byte of the defining value
  std::uint64_t offset = 0; ///< Offset of the marker byte
};

class ObjectTable {
public:
  std::uint32_t append(std::uint8_t marker_byte, std::uint64_t offset) {
    const std::uint32_t index = static_cast<std::uint32_t>(records_.size());
    records_.push_back({marker_byte, offset});
    return index;
  }

  [[nodiscard]] const ObjectRecord& at(std::uint32_t index) const {
    return records_[index];
  }

  [[nodiscard]] bool contains(std::uint32_t index) const noexcept {
    return index < records_.size();
  }

  [[nodiscard]] std::uint32_t size() const noexcept {
    return static_cast<std::uint32_t>(records_.size());
  }

  void clear() noexcept { records_.clear(); }

private:
  std::vector<ObjectRecord> records_;
};

/// All per-top-level-message state. A new MessageState is created for every
/// concatenated top-level message, so reference indices never leak across
/// messages (the required table isolation).
struct MessageState {
  StringTable strings;
  TraitTable traits;
  ObjectTable objects;
  std::uint32_t nesting_depth = 0;
  std::uint64_t byte_count = 0;
};

}  // namespace amf3
