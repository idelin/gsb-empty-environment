#ifndef BTF_CORE_BTF_CORE_HPP
#define BTF_CORE_BTF_CORE_HPP

// btf_core.hpp - zero-dependency C++17 BTF parser and CO-RE relocator.
//
// The library is header-only.  It parses an in-memory .BTF section, builds
// local field paths from CO-RE accessor strings, matches those paths against a
// target (running kernel) BTF image, computes BPF CO-RE relocation values and
// patches 64-bit eBPF instruction words in place.
//
// The caller owns the BTF buffers and must keep them alive while a Btf object
// and any std::string_view obtained from it are in use.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace btfcore {

inline constexpr uint16_t kBtfMagic = 0xEB9F;
inline constexpr uint32_t kMaxAccessorDepth = 64;
inline constexpr uint32_t kMaxTypeNesting = 32;

enum class ByteOrder : uint8_t {
  Little = 0,
  Big = 1,
};

enum class BtfKind : uint8_t {
  Unknown = 0,
  Int = 1,
  Ptr = 2,
  Array = 3,
  Struct = 4,
  Union = 5,
  Enum = 6,
  Fwd = 7,
  Typedef = 8,
  Volatile = 9,
  Const = 10,
  Restrict = 11,
  Func = 12,
  FuncProto = 13,
  Var = 14,
  DataSec = 15,
  Float = 16,
  DeclTag = 17,
  TypeTag = 18,
  Enum64 = 19,
};

inline const char* kind_name(BtfKind kind) noexcept {
  switch (kind) {
    case BtfKind::Unknown:
      return "UNKN";
    case BtfKind::Int:
      return "INT";
    case BtfKind::Ptr:
      return "PTR";
    case BtfKind::Array:
      return "ARRAY";
    case BtfKind::Struct:
      return "STRUCT";
    case BtfKind::Union:
      return "UNION";
    case BtfKind::Enum:
      return "ENUM";
    case BtfKind::Fwd:
      return "FWD";
    case BtfKind::Typedef:
      return "TYPEDEF";
    case BtfKind::Volatile:
      return "VOLATILE";
    case BtfKind::Const:
      return "CONST";
    case BtfKind::Restrict:
      return "RESTRICT";
    case BtfKind::Func:
      return "FUNC";
    case BtfKind::FuncProto:
      return "FUNC_PROTO";
    case BtfKind::Var:
      return "VAR";
    case BtfKind::DataSec:
      return "DATASEC";
    case BtfKind::Float:
      return "FLOAT";
    case BtfKind::DeclTag:
      return "DECL_TAG";
    case BtfKind::TypeTag:
      return "TYPE_TAG";
    case BtfKind::Enum64:
      return "ENUM64";
  }
  return "?";
}

inline constexpr bool is_modifier_kind(BtfKind kind) noexcept {
  return kind == BtfKind::Typedef || kind == BtfKind::Volatile ||
         kind == BtfKind::Const || kind == BtfKind::Restrict ||
         kind == BtfKind::TypeTag;
}

inline constexpr bool is_composite_kind(BtfKind kind) noexcept {
  return kind == BtfKind::Struct || kind == BtfKind::Union;
}

inline constexpr bool is_enum_kind(BtfKind kind) noexcept {
  return kind == BtfKind::Enum || kind == BtfKind::Enum64;
}

// ---------------------------------------------------------------------------
// Low level helpers
// ---------------------------------------------------------------------------

inline int32_t u32_as_i32(uint32_t value) noexcept {
  int32_t out = 0;
  std::memcpy(&out, &value, sizeof(out));
  return out;
}

inline int64_t u64_as_i64(uint64_t value) noexcept {
  int64_t out = 0;
  std::memcpy(&out, &value, sizeof(out));
  return out;
}

inline uint64_t i64_as_u64(int64_t value) noexcept {
  uint64_t out = 0;
  std::memcpy(&out, &value, sizeof(out));
  return out;
}

// BTF "flavors" are local names of the form "name___flavor".  Kernel BTF may
// carry the same suffix, so comparisons are done on the base name.
inline std::string_view strip_flavor(std::string_view name) noexcept {
  const size_t pos = name.find("___");
  if (pos != std::string_view::npos && pos > 0) {
    return name.substr(0, pos);
  }
  return name;
}

inline bool names_match(std::string_view a, std::string_view b) noexcept {
  if (a.empty() || b.empty()) {
    return a.empty() && b.empty();
  }
  if (a == b) {
    return true;
  }
  return strip_flavor(a) == strip_flavor(b);
}

// ---------------------------------------------------------------------------
// BTF views
// ---------------------------------------------------------------------------

struct TypeView {
  uint32_t id = 0;
  uint32_t name_off = 0;
  std::string_view name;
  BtfKind kind = BtfKind::Unknown;
  bool kind_flag = false;
  uint32_t vlen = 0;
  uint32_t size = 0;
  uint32_t type = 0;
  const uint8_t* extra = nullptr;
  uint32_t extra_len = 0;
};

struct MemberView {
  std::string_view name;
  uint32_t type_id = 0;
  uint32_t bit_offset = 0;
  uint32_t bitfield_size = 0;
  bool is_bitfield = false;
};

struct IntView {
  uint32_t encoding = 0;
  uint32_t bit_offset = 0;
  uint32_t bits = 0;
  bool is_signed = false;
  bool is_char = false;
  bool is_bool = false;
};

struct ArrayView {
  uint32_t elem_type = 0;
  uint32_t index_type = 0;
  uint32_t nelems = 0;
};

struct EnumValueView {
  std::string_view name;
  int64_t value = 0;
};

// ---------------------------------------------------------------------------
// BTF image
// ---------------------------------------------------------------------------

class Btf {
 public:
  Btf() = default;

  Btf(const void* data, size_t size) { reset(data, size); }

  bool reset(const void* data, size_t size) {
    data_ = static_cast<const uint8_t*>(data);
    size_ = size;
    types_ = nullptr;
    types_len_ = 0;
    strs_ = nullptr;
    strs_len_ = 0;
    type_count_ = 0;
    type_offsets_.clear();
    valid_ = false;
    error_.clear();

    if (data_ == nullptr || size_ < 24) {
      return fail("BTF buffer is smaller than the 24 byte header");
    }

    const uint8_t b0 = data_[0];
    const uint8_t b1 = data_[1];
    if (b0 == 0x9F && b1 == 0xEB) {
      order_ = ByteOrder::Little;
    } else if (b0 == 0xEB && b1 == 0x9F) {
      order_ = ByteOrder::Big;
    } else {
      return fail("bad BTF magic");
    }

    if (data_[2] != 1) {
      return fail("unsupported BTF version");
    }

    const uint32_t hdr_len = rd32(data_ + 4);
    const uint32_t type_off = rd32(data_ + 8);
    const uint32_t type_len = rd32(data_ + 12);
    const uint32_t str_off = rd32(data_ + 16);
    const uint32_t str_len = rd32(data_ + 20);

    const size_t hdr = static_cast<size_t>(hdr_len);
    if (hdr < 24 || hdr > size_) {
      return fail("invalid BTF header length");
    }

    const size_t toff = static_cast<size_t>(type_off);
    const size_t tlen = static_cast<size_t>(type_len);
    const size_t soff = static_cast<size_t>(str_off);
    const size_t slen = static_cast<size_t>(str_len);

    if (toff > size_ - hdr || tlen > size_ - hdr - toff) {
      return fail("BTF type section exceeds buffer");
    }
    if (soff > size_ - hdr || slen > size_ - hdr - soff) {
      return fail("BTF string section exceeds buffer");
    }

    types_ = data_ + hdr + toff;
    types_len_ = tlen;
    strs_ = data_ + hdr + soff;
    strs_len_ = slen;

    if (!scan_types()) {
      return false;
    }

    valid_ = true;
    return true;
  }

  bool valid() const noexcept { return valid_; }
  const std::string& error() const noexcept { return error_; }
  ByteOrder order() const noexcept { return order_; }
  uint32_t type_count() const noexcept { return type_count_; }

  bool name_at(uint32_t off, std::string_view& out) const noexcept {
    if (off == 0) {
      out = std::string_view();
      return true;
    }
    if (strs_ == nullptr || off >= strs_len_) {
      return false;
    }
    const uint8_t* start = strs_ + off;
    const void* nul = std::memchr(start, '\0', strs_len_ - static_cast<size_t>(off));
    if (nul == nullptr) {
      return false;
    }
    const auto* end = static_cast<const uint8_t*>(nul);
    out = std::string_view(reinterpret_cast<const char*>(start),
                           static_cast<size_t>(end - start));
    return true;
  }

  bool type(uint32_t id, TypeView& out) const {
    out = TypeView();
    if (!valid_) {
      return false;
    }
    if (id == 0 || static_cast<size_t>(id) > type_offsets_.size()) {
      return false;
    }
    return decode_type(id, out);
  }

  // Follows TYPEDEF/CONST/VOLATILE/RESTRICT/TYPE_TAG chains until a real type
  // is reached.  Returns the resolved type id.
  bool resolve_modifiers(uint32_t id, uint32_t& resolved) const {
    for (uint32_t depth = 0; depth < kMaxTypeNesting; ++depth) {
      TypeView view;
      if (!type(id, view)) {
        return false;
      }
      if (!is_modifier_kind(view.kind)) {
        resolved = id;
        return true;
      }
      if (view.type == 0 || view.type == id) {
        return false;
      }
      id = view.type;
    }
    return false;
  }

  bool resolve_size_bytes(uint32_t id, uint64_t& out, std::string& err) const {
    return resolve_size_bytes_impl(id, out, err, 0);
  }

  bool int_info(const TypeView& view, IntView& out) const {
    out = IntView();
    if (view.kind != BtfKind::Int || view.extra == nullptr || view.extra_len < 4) {
      return false;
    }
    const uint32_t data = rd32(view.extra);
    out.encoding = (data >> 24) & 0x0Fu;
    out.bit_offset = (data >> 16) & 0xFFu;
    out.bits = data & 0xFFu;
    out.is_signed = (out.encoding & 0x01u) != 0;
    out.is_char = (out.encoding & 0x02u) != 0;
    out.is_bool = (out.encoding & 0x04u) != 0;
    return true;
  }

  bool array_info(const TypeView& view, ArrayView& out) const {
    out = ArrayView();
    if (view.kind != BtfKind::Array || view.extra == nullptr || view.extra_len < 12) {
      return false;
    }
    out.elem_type = rd32(view.extra);
    out.index_type = rd32(view.extra + 4);
    out.nelems = rd32(view.extra + 8);
    return true;
  }

  bool member(const TypeView& view, uint32_t index, MemberView& out) const {
    out = MemberView();
    if (!is_composite_kind(view.kind) || view.extra == nullptr) {
      return false;
    }
    if (index >= view.vlen) {
      return false;
    }
    const uint8_t* p = view.extra + static_cast<size_t>(index) * 12u;
    const uint32_t name_off = rd32(p);
    const uint32_t member_type = rd32(p + 4);
    const uint32_t raw_offset = rd32(p + 8);
    std::string_view name;
    if (!name_at(name_off, name)) {
      return false;
    }
    out.name = name;
    out.type_id = member_type;
    if (view.kind_flag) {
      out.bitfield_size = (raw_offset >> 24) & 0xFFu;
      out.bit_offset = raw_offset & 0x00FFFFFFu;
    } else {
      out.bitfield_size = 0;
      out.bit_offset = raw_offset;
    }
    out.is_bitfield = out.bitfield_size != 0;
    return true;
  }

  bool enum_value(const TypeView& view, uint32_t index, EnumValueView& out) const {
    out = EnumValueView();
    if (view.extra == nullptr || index >= view.vlen) {
      return false;
    }
    if (view.kind == BtfKind::Enum) {
      const uint8_t* p = view.extra + static_cast<size_t>(index) * 8u;
      const uint32_t name_off = rd32(p);
      const uint32_t raw_value = rd32(p + 4);
      std::string_view name;
      if (!name_at(name_off, name)) {
        return false;
      }
      out.name = name;
      out.value = static_cast<int64_t>(u32_as_i32(raw_value));
      return true;
    }
    if (view.kind == BtfKind::Enum64) {
      const uint8_t* p = view.extra + static_cast<size_t>(index) * 12u;
      const uint32_t name_off = rd32(p);
      const uint32_t lo = rd32(p + 4);
      const uint32_t hi = rd32(p + 8);
      std::string_view name;
      if (!name_at(name_off, name)) {
        return false;
      }
      const uint64_t raw = static_cast<uint64_t>(lo) |
                           (static_cast<uint64_t>(hi) << 32u);
      out.name = name;
      out.value = u64_as_i64(raw);
      return true;
    }
    return false;
  }

 private:
  bool fail(const char* message) {
    valid_ = false;
    error_ = message;
    return false;
  }

  uint16_t rd16(const uint8_t* p) const noexcept {
    if (order_ == ByteOrder::Little) {
      return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                                   static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8u));
    }
    return static_cast<uint16_t>(static_cast<uint16_t>(static_cast<uint16_t>(p[0]) << 8u) |
                                 static_cast<uint16_t>(p[1]));
  }

  uint32_t rd32(const uint8_t* p) const noexcept {
    if (order_ == ByteOrder::Little) {
      return static_cast<uint32_t>(p[0]) |
             (static_cast<uint32_t>(p[1]) << 8u) |
             (static_cast<uint32_t>(p[2]) << 16u) |
             (static_cast<uint32_t>(p[3]) << 24u);
    }
    return static_cast<uint32_t>(p[3]) |
           (static_cast<uint32_t>(p[2]) << 8u) |
           (static_cast<uint32_t>(p[1]) << 16u) |
           (static_cast<uint32_t>(p[0]) << 24u);
  }

  static bool kind_extra_size(uint32_t kind, uint32_t vlen, uint64_t& extra) noexcept {
    extra = 0;
    switch (static_cast<BtfKind>(kind)) {
      case BtfKind::Int:
        extra = 4;
        return true;
      case BtfKind::Ptr:
      case BtfKind::Fwd:
      case BtfKind::Typedef:
      case BtfKind::Volatile:
      case BtfKind::Const:
      case BtfKind::Restrict:
      case BtfKind::Func:
      case BtfKind::Float:
      case BtfKind::TypeTag:
        extra = 0;
        return true;
      case BtfKind::Array:
        extra = 12;
        return true;
      case BtfKind::Struct:
      case BtfKind::Union:
      case BtfKind::Enum64:
      case BtfKind::DataSec:
        extra = static_cast<uint64_t>(vlen) * 12u;
        return true;
      case BtfKind::Enum:
      case BtfKind::FuncProto:
        extra = static_cast<uint64_t>(vlen) * 8u;
        return true;
      case BtfKind::Var:
      case BtfKind::DeclTag:
        extra = 4;
        return true;
      case BtfKind::Unknown:
        break;
    }
    return false;
  }

  bool name_ok(uint32_t off) const noexcept {
    if (off == 0) {
      return true;
    }
    if (strs_ == nullptr || off >= strs_len_) {
      return false;
    }
    return std::memchr(strs_ + off, '\0', strs_len_ - static_cast<size_t>(off)) != nullptr;
  }

  bool validate_extra_names(uint32_t kind, uint32_t vlen, const uint8_t* extra) const noexcept {
    if (kind == static_cast<uint32_t>(BtfKind::Struct) ||
        kind == static_cast<uint32_t>(BtfKind::Union)) {
      for (uint32_t i = 0; i < vlen; ++i) {
        if (!name_ok(rd32(extra + static_cast<size_t>(i) * 12u))) {
          return false;
        }
      }
      return true;
    }
    if (kind == static_cast<uint32_t>(BtfKind::Enum)) {
      for (uint32_t i = 0; i < vlen; ++i) {
        if (!name_ok(rd32(extra + static_cast<size_t>(i) * 8u))) {
          return false;
        }
      }
      return true;
    }
    if (kind == static_cast<uint32_t>(BtfKind::Enum64)) {
      for (uint32_t i = 0; i < vlen; ++i) {
        if (!name_ok(rd32(extra + static_cast<size_t>(i) * 12u))) {
          return false;
        }
      }
      return true;
    }
    if (kind == static_cast<uint32_t>(BtfKind::FuncProto)) {
      for (uint32_t i = 0; i < vlen; ++i) {
        if (!name_ok(rd32(extra + static_cast<size_t>(i) * 8u))) {
          return false;
        }
      }
      return true;
    }
    return true;
  }

  bool scan_types() {
    type_offsets_.clear();
    size_t pos = 0;
    while (pos < types_len_) {
      const size_t remaining = types_len_ - pos;
      if (remaining < 12) {
        return fail("truncated BTF type record");
      }
      const uint8_t* p = types_ + pos;
      const uint32_t name_off = rd32(p);
      const uint32_t info = rd32(p + 4);
      const uint32_t kind = (info >> 24) & 0x1Fu;
      const uint32_t vlen = info & 0xFFFFu;

      uint64_t extra = 0;
      if (!kind_extra_size(kind, vlen, extra)) {
        return fail("unsupported BTF kind");
      }
      const uint64_t total = 12u + extra;
      if (total > static_cast<uint64_t>(remaining)) {
        return fail("BTF type record exceeds type section");
      }
      if (!name_ok(name_off)) {
        return fail("BTF type name offset exceeds string section");
      }
      if (!validate_extra_names(kind, vlen, p + 12)) {
        return fail("BTF member name offset exceeds string section");
      }
      if (pos > static_cast<size_t>(std::numeric_limits<uint32_t>::max())) {
        return fail("BTF type section is too large");
      }
      type_offsets_.push_back(static_cast<uint32_t>(pos));
      pos += static_cast<size_t>(total);
    }
    type_count_ = static_cast<uint32_t>(type_offsets_.size());
    return true;
  }

  bool decode_type(uint32_t id, TypeView& out) const {
    const uint32_t off = type_offsets_[static_cast<size_t>(id - 1)];
    const uint8_t* p = types_ + static_cast<size_t>(off);
    const uint32_t name_off = rd32(p);
    const uint32_t info = rd32(p + 4);
    const uint32_t raw = rd32(p + 8);
    const uint32_t kind = (info >> 24) & 0x1Fu;
    const uint32_t vlen = info & 0xFFFFu;

    uint64_t extra = 0;
    if (!kind_extra_size(kind, vlen, extra)) {
      return false;
    }

    out.id = id;
    out.name_off = name_off;
    out.kind = static_cast<BtfKind>(kind);
    out.kind_flag = ((info >> 31) & 1u) != 0;
    out.vlen = vlen;
    out.size = raw;
    out.type = raw;
    out.extra = p + 12;
    out.extra_len = static_cast<uint32_t>(extra);
    if (!name_at(name_off, out.name)) {
      return false;
    }
    return true;
  }

  bool resolve_size_bytes_impl(uint32_t id, uint64_t& out, std::string& err,
                               uint32_t depth) const {
    out = 0;
    if (depth >= kMaxTypeNesting) {
      err = "BTF type nesting is too deep (cycle?)";
      return false;
    }
    uint32_t resolved = 0;
    if (!resolve_modifiers(id, resolved)) {
      err = "cannot resolve BTF type modifiers for type id " + std::to_string(id);
      return false;
    }
    TypeView view;
    if (!type(resolved, view)) {
      err = "invalid BTF type id " + std::to_string(resolved);
      return false;
    }
    switch (view.kind) {
      case BtfKind::Int:
      case BtfKind::Struct:
      case BtfKind::Union:
      case BtfKind::Enum:
      case BtfKind::Enum64:
      case BtfKind::Float:
      case BtfKind::DataSec:
        out = static_cast<uint64_t>(view.size);
        return true;
      case BtfKind::Ptr:
        // BTF does not record the pointer width; eBPF targets are 64-bit.
        out = 8;
        return true;
      case BtfKind::Array: {
        ArrayView array;
        if (!array_info(view, array)) {
          err = "invalid BTF array type";
          return false;
        }
        uint64_t elem_size = 0;
        if (!resolve_size_bytes_impl(array.elem_type, elem_size, err, depth + 1)) {
          return false;
        }
        const uint64_t total = elem_size * static_cast<uint64_t>(array.nelems);
        if (array.nelems != 0 && total / static_cast<uint64_t>(array.nelems) != elem_size) {
          err = "BTF array size overflows";
          return false;
        }
        out = total;
        return true;
      }
      case BtfKind::Fwd:
        err = "cannot compute size of forward declaration";
        return false;
      case BtfKind::Unknown:
      case BtfKind::Typedef:
      case BtfKind::Volatile:
      case BtfKind::Const:
      case BtfKind::Restrict:
      case BtfKind::Func:
      case BtfKind::FuncProto:
      case BtfKind::Var:
      case BtfKind::DeclTag:
      case BtfKind::TypeTag:
        err = std::string("cannot compute size of BTF kind ") + kind_name(view.kind);
        return false;
    }
    err = "unknown BTF kind";
    return false;
  }

  const uint8_t* data_ = nullptr;
  size_t size_ = 0;
  const uint8_t* types_ = nullptr;
  size_t types_len_ = 0;
  const uint8_t* strs_ = nullptr;
  size_t strs_len_ = 0;
  ByteOrder order_ = ByteOrder::Little;
  uint32_t type_count_ = 0;
  std::vector<uint32_t> type_offsets_;
  bool valid_ = false;
  std::string error_;
};

// ---------------------------------------------------------------------------
// Type helpers
// ---------------------------------------------------------------------------

inline bool type_bit_size(const Btf& btf, uint32_t type_id, uint32_t& bits,
                          std::string& err) {
  uint64_t bytes = 0;
  if (!btf.resolve_size_bytes(type_id, bytes, err)) {
    return false;
  }
  if (bytes > static_cast<uint64_t>(std::numeric_limits<uint32_t>::max() / 8u)) {
    err = "BTF type is too large";
    return false;
  }
  bits = static_cast<uint32_t>(bytes * 8u);
  return true;
}

// Returns signedness for FIELD_SIGNED.  Enums are treated as signed, matching
// libbpf behaviour.
inline bool type_is_signed(const Btf& btf, uint32_t type_id, bool& is_signed,
                           std::string& err) {
  uint32_t resolved = 0;
  if (!btf.resolve_modifiers(type_id, resolved)) {
    err = "cannot resolve field type";
    return false;
  }
  TypeView view;
  if (!btf.type(resolved, view)) {
    err = "invalid field type id";
    return false;
  }
  if (view.kind == BtfKind::Int) {
    IntView info;
    if (!btf.int_info(view, info)) {
      err = "invalid BTF int metadata";
      return false;
    }
    is_signed = info.is_signed;
    return true;
  }
  if (is_enum_kind(view.kind)) {
    is_signed = true;
    return true;
  }
  is_signed = false;
  return true;
}

// Structural compatibility used for target matching.  Composite types only
// need to agree on struct vs union: kernels are allowed to reorder, insert and
// resize fields.  Scalars must agree on storage width, arrays on element type,
// pointers are compared loosely.  Signedness is intentionally not part of int
// compatibility because FIELD_SIGNED reports it at relocation time.
inline bool types_compatible(const Btf& local, uint32_t local_id,
                             const Btf& target, uint32_t target_id,
                             uint32_t depth = 0) {
  if (depth >= kMaxTypeNesting) {
    return true;
  }
  uint32_t local_resolved = 0;
  uint32_t target_resolved = 0;
  if (!local.resolve_modifiers(local_id, local_resolved) ||
      !target.resolve_modifiers(target_id, target_resolved)) {
    return false;
  }
  TypeView lt;
  TypeView tt;
  if (!local.type(local_resolved, lt) || !target.type(target_resolved, tt)) {
    return false;
  }
  if (lt.kind != tt.kind) {
    return false;
  }
  switch (lt.kind) {
    case BtfKind::Int: {
      // FIELD_SIGNED exists to adapt to signedness changes across kernels;
      // only the storage width is part of structural compatibility.
      return lt.size == tt.size;
    }
    case BtfKind::Enum:
    case BtfKind::Enum64:
    case BtfKind::Float:
      return lt.size == tt.size;
    case BtfKind::Ptr:
      return true;
    case BtfKind::Array: {
      ArrayView la;
      ArrayView ta;
      if (!local.array_info(lt, la) || !target.array_info(tt, ta)) {
        return false;
      }
      // Kernels are allowed to grow fixed-size arrays; the accessed index is
      // validated during matching against the target element count.
      return types_compatible(local, la.elem_type, target, ta.elem_type, depth + 1);
    }
    case BtfKind::Struct:
    case BtfKind::Union:
    case BtfKind::Fwd:
    case BtfKind::Func:
    case BtfKind::FuncProto:
      return true;
    case BtfKind::Unknown:
    case BtfKind::Typedef:
    case BtfKind::Volatile:
    case BtfKind::Const:
    case BtfKind::Restrict:
    case BtfKind::Var:
    case BtfKind::DataSec:
    case BtfKind::DeclTag:
    case BtfKind::TypeTag:
      return false;
  }
  return false;
}

// ---------------------------------------------------------------------------
// CO-RE accessor strings
// ---------------------------------------------------------------------------

struct CoreAccessor {
  std::vector<uint32_t> indices;
};

inline bool parse_core_accessor(std::string_view text, CoreAccessor& out,
                                std::string& err) {
  out.indices.clear();
  if (text.empty()) {
    err = "empty CO-RE accessor string";
    return false;
  }
  size_t start = 0;
  while (true) {
    const size_t colon = text.find(':', start);
    const size_t end = colon == std::string_view::npos ? text.size() : colon;
    const std::string_view part = text.substr(start, end - start);
    if (part.empty()) {
      err = "empty component in CO-RE accessor string";
      return false;
    }
    uint64_t value = 0;
    for (const char ch : part) {
      if (ch < '0' || ch > '9') {
        err = "non-numeric CO-RE accessor component";
        return false;
      }
      value = value * 10u + static_cast<uint64_t>(ch - '0');
      if (value > static_cast<uint64_t>(std::numeric_limits<uint32_t>::max())) {
        err = "CO-RE accessor component overflows uint32";
        return false;
      }
    }
    if (out.indices.size() >= kMaxAccessorDepth) {
      err = "CO-RE accessor is too deep";
      return false;
    }
    out.indices.push_back(static_cast<uint32_t>(value));
    if (colon == std::string_view::npos) {
      break;
    }
    start = colon + 1;
  }
  return true;
}

struct FieldStep {
  std::string name;
  uint32_t type_id = 0;
  uint32_t bit_offset = 0;
  uint32_t bitfield_size = 0;
  bool is_bitfield = false;
  bool is_array_index = false;
  bool is_root_index = false;
  uint32_t index = 0;
};

struct LocalFieldPath {
  uint32_t root_type_id = 0;
  uint32_t final_type_id = 0;
  uint32_t bit_offset = 0;
  uint32_t bitfield_size = 0;
  bool is_bitfield = false;
  std::string field_name;
  std::vector<FieldStep> steps;
};

// Resolves an index chain against local BTF.  Modifier types are followed
// transparently and anonymous struct/union levels are traversed without adding
// a named step to the path.
inline bool build_local_field_path(const Btf& btf, uint32_t root_type_id,
                                   const std::vector<uint32_t>& indices,
                                   LocalFieldPath& out, std::string& err) {
  out = LocalFieldPath();
  out.root_type_id = root_type_id;
  uint32_t current = root_type_id;
  uint64_t total_bits = 0;
  uint32_t last_bitfield_size = 0;
  bool last_is_bitfield = false;
  std::string last_name;

  // The accessor string starts with the root GEP index (normally 0).  A
  // non-zero value treats the root type as an array of root-sized elements,
  // matching LLVM's "s[10]->field" encoding.
  if (!indices.empty() && indices[0] != 0) {
    uint32_t root_bits = 0;
    if (!type_bit_size(btf, root_type_id, root_bits, err)) {
      return false;
    }
    const uint64_t contribution =
        static_cast<uint64_t>(indices[0]) * static_cast<uint64_t>(root_bits);
    total_bits += contribution;
    if (total_bits > static_cast<uint64_t>(std::numeric_limits<uint32_t>::max())) {
      err = "local root index offset overflows uint32";
      return false;
    }
    FieldStep step;
    step.type_id = root_type_id;
    step.bit_offset = static_cast<uint32_t>(contribution);
    step.is_root_index = true;
    step.index = indices[0];
    out.steps.push_back(std::move(step));
  }

  for (size_t position = 1; position < indices.size(); ++position) {
    const uint32_t index = indices[position];
    uint32_t resolved = 0;
    if (!btf.resolve_modifiers(current, resolved)) {
      err = "cannot resolve local BTF type id " + std::to_string(current);
      return false;
    }
    TypeView view;
    if (!btf.type(resolved, view)) {
      err = "invalid local BTF type id " + std::to_string(resolved);
      return false;
    }

    if (is_composite_kind(view.kind)) {
      MemberView m;
      if (!btf.member(view, index, m)) {
        // Some producers omit anonymous struct/union levels from the
        // accessor chain.  If the index does not fit the current composite,
        // transparently descend a single anonymous member and retry.
        bool resolved_member = false;
        for (uint32_t depth = 0; depth < kMaxTypeNesting; ++depth) {
          std::vector<MemberView> anonymous;
          for (uint32_t i = 0; i < view.vlen; ++i) {
            MemberView candidate;
            if (!btf.member(view, i, candidate)) {
              err = "corrupt local BTF member record";
              return false;
            }
            if (candidate.name.empty()) {
              uint32_t candidate_resolved = 0;
              TypeView candidate_view;
              if (!btf.resolve_modifiers(candidate.type_id, candidate_resolved) ||
                  !btf.type(candidate_resolved, candidate_view)) {
                err = "corrupt anonymous local member type";
                return false;
              }
              if (is_composite_kind(candidate_view.kind)) {
                anonymous.push_back(candidate);
              }
            }
          }
          if (anonymous.size() != 1) {
            err = "local member index " + std::to_string(index) +
                  " is out of range for " + kind_name(view.kind) + " '" +
                  std::string(view.name) + "'";
            return false;
          }
          total_bits += static_cast<uint64_t>(anonymous[0].bit_offset);
          if (total_bits >
              static_cast<uint64_t>(std::numeric_limits<uint32_t>::max())) {
            err = "local field bit offset overflows uint32";
            return false;
          }
          current = anonymous[0].type_id;
          if (!btf.resolve_modifiers(current, resolved) ||
              !btf.type(resolved, view) || !is_composite_kind(view.kind)) {
            err = "anonymous local member is not a struct/union";
            return false;
          }
          if (btf.member(view, index, m)) {
            resolved_member = true;
            break;
          }
        }
        if (!resolved_member) {
          err = "local member index " + std::to_string(index) +
                " is out of range";
          return false;
        }
      }
      total_bits += static_cast<uint64_t>(m.bit_offset);
      if (total_bits > static_cast<uint64_t>(std::numeric_limits<uint32_t>::max())) {
        err = "local field bit offset overflows uint32";
        return false;
      }
      if (m.name.empty()) {
        uint32_t member_resolved = 0;
        TypeView member_view;
        if (!btf.resolve_modifiers(m.type_id, member_resolved) ||
            !btf.type(member_resolved, member_view) ||
            !is_composite_kind(member_view.kind)) {
          err = "anonymous local member is not a struct/union";
          return false;
        }
        current = m.type_id;
        continue;
      }
      FieldStep step;
      step.name = std::string(m.name);
      step.type_id = m.type_id;
      step.bit_offset = m.bit_offset;
      step.bitfield_size = m.bitfield_size;
      step.is_bitfield = m.is_bitfield;
      out.steps.push_back(std::move(step));
      last_name = std::string(m.name);
      last_bitfield_size = m.bitfield_size;
      last_is_bitfield = m.is_bitfield;
      current = m.type_id;
      continue;
    }

    if (view.kind == BtfKind::Array) {
      ArrayView array;
      if (!btf.array_info(view, array)) {
        err = "invalid local array type";
        return false;
      }
      if (index >= array.nelems) {
        err = "local array index " + std::to_string(index) + " is out of range";
        return false;
      }
      uint32_t elem_bits = 0;
      if (!type_bit_size(btf, array.elem_type, elem_bits, err)) {
        return false;
      }
      const uint64_t contribution = static_cast<uint64_t>(index) *
                                    static_cast<uint64_t>(elem_bits);
      total_bits += contribution;
      if (total_bits > static_cast<uint64_t>(std::numeric_limits<uint32_t>::max())) {
        err = "local array offset overflows uint32";
        return false;
      }
      FieldStep step;
      step.type_id = array.elem_type;
      step.bit_offset = static_cast<uint32_t>(contribution);
      step.is_array_index = true;
      step.index = index;
      out.steps.push_back(std::move(step));
      last_name.clear();
      last_bitfield_size = 0;
      last_is_bitfield = false;
      current = array.elem_type;
      continue;
    }

    err = std::string("cannot index into local BTF kind ") + kind_name(view.kind);
    return false;
  }

  out.final_type_id = current;
  out.bit_offset = static_cast<uint32_t>(total_bits);
  out.bitfield_size = last_bitfield_size;
  out.is_bitfield = last_is_bitfield;
  out.field_name = last_name;
  return true;
}

// ---------------------------------------------------------------------------
// Target matching
// ---------------------------------------------------------------------------

enum class MatchOutcome : uint8_t {
  Matched = 0,
  Missing = 1,
  Ambiguous = 2,
  Error = 3,
};

struct TargetFieldPath {
  uint32_t root_id = 0;
  uint32_t type_id = 0;
  uint32_t bit_offset = 0;
  uint32_t bitfield_size = 0;
  bool is_bitfield = false;
  std::vector<uint32_t> anonymous_chain;
};

struct MemberMatch {
  uint32_t type_id = 0;
  uint32_t bit_offset = 0;
  uint32_t bitfield_size = 0;
  bool is_bitfield = false;
  bool exact_name = false;
};

inline bool collect_named_members(const Btf& btf, uint32_t composite_id,
                                  std::string_view name, uint64_t base_bits,
                                  uint32_t depth, std::vector<MemberMatch>& out,
                                  std::string& err) {
  if (depth >= kMaxTypeNesting) {
    err = "target anonymous nesting is too deep";
    return false;
  }
  uint32_t resolved = 0;
  if (!btf.resolve_modifiers(composite_id, resolved)) {
    err = "cannot resolve target BTF type id " + std::to_string(composite_id);
    return false;
  }
  TypeView view;
  if (!btf.type(resolved, view)) {
    err = "invalid target BTF type id " + std::to_string(resolved);
    return false;
  }
  if (!is_composite_kind(view.kind)) {
    return true;
  }
  for (uint32_t i = 0; i < view.vlen; ++i) {
    MemberView m;
    if (!btf.member(view, i, m)) {
      err = "corrupt target BTF member record";
      return false;
    }
    if (names_match(m.name, name)) {
      MemberMatch match;
      match.type_id = m.type_id;
      match.bitfield_size = m.bitfield_size;
      match.is_bitfield = m.is_bitfield;
      match.exact_name = m.name == name;
      const uint64_t absolute = base_bits + static_cast<uint64_t>(m.bit_offset);
      if (absolute > static_cast<uint64_t>(std::numeric_limits<uint32_t>::max())) {
        err = "target field bit offset overflows uint32";
        return false;
      }
      match.bit_offset = static_cast<uint32_t>(absolute);
      out.push_back(match);
      continue;
    }
    if (m.name.empty()) {
      uint32_t member_resolved = 0;
      TypeView member_view;
      if (!btf.resolve_modifiers(m.type_id, member_resolved) ||
          !btf.type(member_resolved, member_view)) {
        err = "corrupt anonymous target member type";
        return false;
      }
      if (!is_composite_kind(member_view.kind)) {
        continue;
      }
      const uint64_t nested_base = base_bits + static_cast<uint64_t>(m.bit_offset);
      if (nested_base > static_cast<uint64_t>(std::numeric_limits<uint32_t>::max())) {
        err = "target anonymous offset overflows uint32";
        return false;
      }
      if (!collect_named_members(btf, m.type_id, name, nested_base, depth + 1, out,
                                 err)) {
        return false;
      }
    }
  }
  return true;
}

inline MatchOutcome match_target_field(const Btf& local,
                                       const LocalFieldPath& local_path,
                                       const Btf& target, uint32_t target_root,
                                       TargetFieldPath& out, std::string& err) {
  out = TargetFieldPath();
  out.root_id = target_root;
  uint32_t current = target_root;
  uint64_t total_bits = 0;
  uint32_t last_bitfield_size = 0;
  bool last_is_bitfield = false;

  for (const FieldStep& step : local_path.steps) {
    if (step.is_root_index) {
      uint32_t root_bits = 0;
      if (!type_bit_size(target, current, root_bits, err)) {
        return MatchOutcome::Error;
      }
      total_bits += static_cast<uint64_t>(step.index) *
                    static_cast<uint64_t>(root_bits);
      if (total_bits > static_cast<uint64_t>(std::numeric_limits<uint32_t>::max())) {
        err = "target root index offset overflows uint32";
        return MatchOutcome::Error;
      }
      continue;
    }
    uint32_t resolved = 0;
    if (!target.resolve_modifiers(current, resolved)) {
      err = "cannot resolve target BTF type id " + std::to_string(current);
      return MatchOutcome::Error;
    }
    TypeView view;
    if (!target.type(resolved, view)) {
      err = "invalid target BTF type id " + std::to_string(resolved);
      return MatchOutcome::Error;
    }

    if (step.is_array_index) {
      if (view.kind != BtfKind::Array) {
        return MatchOutcome::Missing;
      }
      ArrayView array;
      if (!target.array_info(view, array)) {
        err = "invalid target array type";
        return MatchOutcome::Error;
      }
      if (step.index >= array.nelems) {
        return MatchOutcome::Missing;
      }
      if (!types_compatible(local, step.type_id, target, array.elem_type)) {
        return MatchOutcome::Missing;
      }
      uint32_t elem_bits = 0;
      if (!type_bit_size(target, array.elem_type, elem_bits, err)) {
        return MatchOutcome::Error;
      }
      total_bits += static_cast<uint64_t>(step.index) *
                    static_cast<uint64_t>(elem_bits);
      if (total_bits > static_cast<uint64_t>(std::numeric_limits<uint32_t>::max())) {
        err = "target array bit offset overflows uint32";
        return MatchOutcome::Error;
      }
      current = array.elem_type;
      last_bitfield_size = 0;
      last_is_bitfield = false;
      continue;
    }

    if (!is_composite_kind(view.kind)) {
      return MatchOutcome::Missing;
    }
    std::vector<MemberMatch> matches;
    if (!collect_named_members(target, current, step.name, total_bits, 0, matches,
                               err)) {
      return MatchOutcome::Error;
    }
    std::vector<MemberMatch> compatible;
    compatible.reserve(matches.size());
    for (const MemberMatch& match : matches) {
      if (types_compatible(local, step.type_id, target, match.type_id)) {
        compatible.push_back(match);
      }
    }
    if (compatible.empty()) {
      return MatchOutcome::Missing;
    }
    size_t exact_count = 0;
    size_t exact_index = 0;
    for (size_t i = 0; i < compatible.size(); ++i) {
      if (compatible[i].exact_name) {
        ++exact_count;
        exact_index = i;
      }
    }
    if (compatible.size() > 1) {
      if (exact_count != 1) {
        err = "ambiguous target match for field '" + step.name + "'";
        return MatchOutcome::Ambiguous;
      }
      const MemberMatch& chosen = compatible[exact_index];
      total_bits = chosen.bit_offset;
      current = chosen.type_id;
      last_bitfield_size = chosen.bitfield_size;
      last_is_bitfield = chosen.is_bitfield;
      continue;
    }
    const MemberMatch& chosen = compatible.front();
    total_bits = chosen.bit_offset;
    current = chosen.type_id;
    last_bitfield_size = chosen.bitfield_size;
    last_is_bitfield = chosen.is_bitfield;
  }

  out.type_id = current;
  out.bit_offset = static_cast<uint32_t>(total_bits);
  out.bitfield_size = last_bitfield_size;
  out.is_bitfield = last_is_bitfield;
  return MatchOutcome::Matched;
}

// Finds target types corresponding to a local root type.  Exact names win over
// "___flavor" matches; duplicate resolved types are collapsed.
inline bool find_target_roots(const Btf& local, uint32_t local_root_id,
                              const Btf& target, std::vector<uint32_t>& roots,
                              std::string& err) {
  roots.clear();
  uint32_t local_resolved = 0;
  if (!local.resolve_modifiers(local_root_id, local_resolved)) {
    err = "cannot resolve local root type id " + std::to_string(local_root_id);
    return false;
  }
  TypeView local_view;
  if (!local.type(local_resolved, local_view)) {
    err = "invalid local root type";
    return false;
  }
  if (local_view.name.empty()) {
    err = "local root type has no name";
    return false;
  }

  struct Candidate {
    uint32_t resolved = 0;
    uint32_t score = 0;
  };
  std::vector<Candidate> candidates;
  for (uint32_t id = 1; id <= target.type_count(); ++id) {
    TypeView view;
    if (!target.type(id, view)) {
      continue;
    }
    if (view.name.empty() || !names_match(local_view.name, view.name)) {
      continue;
    }
    if (!types_compatible(local, local_root_id, target, id)) {
      continue;
    }
    uint32_t resolved = 0;
    if (!target.resolve_modifiers(id, resolved)) {
      continue;
    }
    const uint32_t score = view.name == local_view.name ? 2u : 1u;
    bool merged = false;
    for (Candidate& candidate : candidates) {
      if (candidate.resolved == resolved) {
        if (score > candidate.score) {
          candidate.score = score;
        }
        merged = true;
        break;
      }
    }
    if (!merged) {
      candidates.push_back(Candidate{resolved, score});
    }
  }

  uint32_t best = 0;
  for (const Candidate& candidate : candidates) {
    if (candidate.score > best) {
      best = candidate.score;
    }
  }
  for (const Candidate& candidate : candidates) {
    if (candidate.score == best) {
      roots.push_back(candidate.resolved);
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// Relocations
// ---------------------------------------------------------------------------

enum class CoreReloKind : uint32_t {
  FieldByteOffset = 0,
  FieldByteSize = 1,
  FieldExists = 2,
  FieldSigned = 3,
  FieldLshiftU64 = 4,
  FieldRshiftU64 = 5,
  EnumvalValue = 11,
};

inline const char* relo_kind_name(CoreReloKind kind) noexcept {
  switch (kind) {
    case CoreReloKind::FieldByteOffset:
      return "FIELD_BYTE_OFFSET";
    case CoreReloKind::FieldByteSize:
      return "FIELD_BYTE_SIZE";
    case CoreReloKind::FieldExists:
      return "FIELD_EXISTS";
    case CoreReloKind::FieldSigned:
      return "FIELD_SIGNED";
    case CoreReloKind::FieldLshiftU64:
      return "FIELD_LSHIFT_U64";
    case CoreReloKind::FieldRshiftU64:
      return "FIELD_RSHIFT_U64";
    case CoreReloKind::EnumvalValue:
      return "ENUMVAL_VALUE";
  }
  return "?";
}

struct CoreReloResult {
  bool ok = false;
  bool field_exists = false;
  bool is_signed = false;
  uint64_t value = 0;
  uint32_t local_root_id = 0;
  uint32_t target_root_id = 0;
  uint32_t local_bit_offset = 0;
  uint32_t target_bit_offset = 0;
  uint32_t field_bit_size = 0;
  uint32_t byte_size = 0;
  CoreReloKind kind = CoreReloKind::FieldByteOffset;
  std::string error;
};

inline bool relocation_error(CoreReloResult& result, std::string message) {
  result.ok = false;
  result.error = std::move(message);
  return false;
}

inline bool compute_field_relocation(const Btf& local, const Btf& target,
                                     uint32_t root_type_id,
                                     const CoreAccessor& accessor,
                                     CoreReloKind kind, CoreReloResult& result) {
  LocalFieldPath local_path;
  if (!build_local_field_path(local, root_type_id, accessor.indices, local_path,
                              result.error)) {
    return relocation_error(result, result.error);
  }
  result.local_root_id = local_path.root_type_id;
  result.local_bit_offset = local_path.bit_offset;

  std::vector<uint32_t> roots;
  std::string err;
  if (!find_target_roots(local, root_type_id, target, roots, err)) {
    return relocation_error(result, err);
  }
  if (roots.empty()) {
    if (kind == CoreReloKind::FieldExists) {
      result.ok = true;
      result.field_exists = false;
      result.value = 0;
      return true;
    }
    TypeView local_view;
    (void)local.type(local_path.root_type_id, local_view);
    return relocation_error(result, "target BTF type '" +
                                        std::string(local_view.name) +
                                        "' was not found");
  }

  uint32_t matched_count = 0;
  uint32_t ambiguous_count = 0;
  TargetFieldPath chosen;
  uint32_t chosen_root = 0;
  std::string ambiguous_error;
  for (const uint32_t root : roots) {
    TargetFieldPath path;
    const MatchOutcome outcome =
        match_target_field(local, local_path, target, root, path, err);
    if (outcome == MatchOutcome::Error) {
      return relocation_error(result, err);
    }
    if (outcome == MatchOutcome::Ambiguous) {
      ++ambiguous_count;
      if (ambiguous_error.empty()) {
        ambiguous_error = err;
      }
      continue;
    }
    if (outcome == MatchOutcome::Matched) {
      ++matched_count;
      chosen = std::move(path);
      chosen_root = root;
    }
  }

  if (matched_count == 0 && ambiguous_count == 0) {
    if (kind == CoreReloKind::FieldExists) {
      result.ok = true;
      result.field_exists = false;
      result.value = 0;
      return true;
    }
    return relocation_error(result, "field '" + local_path.field_name +
                                        "' was not found in target BTF");
  }
  if (matched_count > 1 || ambiguous_count > 0) {
    if (ambiguous_error.empty()) {
      ambiguous_error = "multiple target types match the local root type";
    }
    return relocation_error(result, ambiguous_error);
  }

  result.target_root_id = chosen_root;
  result.target_bit_offset = chosen.bit_offset;
  result.field_exists = true;

  if (kind == CoreReloKind::FieldExists) {
    result.ok = true;
    result.value = 1;
    return true;
  }
  if (kind == CoreReloKind::FieldByteOffset) {
    result.ok = true;
    result.value = static_cast<uint64_t>(chosen.bit_offset / 8u);
    result.byte_size = 0;
    return true;
  }

  bool signed_value = false;
  if (kind == CoreReloKind::FieldSigned) {
    if (!type_is_signed(target, chosen.type_id, signed_value, result.error)) {
      return relocation_error(result, result.error);
    }
    result.is_signed = signed_value;
    result.ok = true;
    result.value = signed_value ? 1u : 0u;
    return true;
  }

  uint32_t field_bits = 0;
  if (chosen.bitfield_size != 0) {
    field_bits = chosen.bitfield_size;
  } else if (!type_bit_size(target, chosen.type_id, field_bits, result.error)) {
    return relocation_error(result, result.error);
  }
  result.field_bit_size = field_bits;
  result.byte_size = field_bits / 8u;

  if (kind == CoreReloKind::FieldByteSize) {
    result.ok = true;
    result.value = static_cast<uint64_t>(result.byte_size);
    return true;
  }
  if (kind == CoreReloKind::FieldLshiftU64 ||
      kind == CoreReloKind::FieldRshiftU64) {
    const uint32_t bit_in_byte = chosen.bit_offset % 8u;
    if (field_bits == 0 || field_bits > 64u || bit_in_byte + field_bits > 64u) {
      return relocation_error(result,
                              "bitfield does not fit into a 64-bit shift window");
    }
    result.ok = true;
    if (kind == CoreReloKind::FieldLshiftU64) {
      result.value = static_cast<uint64_t>(64u - bit_in_byte - field_bits);
    } else {
      result.value = static_cast<uint64_t>(64u - field_bits);
    }
    return true;
  }
  return relocation_error(result, "unsupported relocation kind");
}

inline bool find_enum_value(const Btf& btf, uint32_t enum_id,
                            std::string_view name, bool& found, int64_t& value,
                            bool& ambiguous, std::string& err) {
  found = false;
  ambiguous = false;
  value = 0;
  uint32_t resolved = 0;
  if (!btf.resolve_modifiers(enum_id, resolved)) {
    err = "cannot resolve enum type";
    return false;
  }
  TypeView view;
  if (!btf.type(resolved, view) || !is_enum_kind(view.kind)) {
    err = "target type is not an enum";
    return false;
  }
  bool found_exact = false;
  bool found_flavor = false;
  bool exact_ambiguous = false;
  bool flavor_ambiguous = false;
  int64_t exact_value = 0;
  int64_t flavor_value = 0;
  for (uint32_t i = 0; i < view.vlen; ++i) {
    EnumValueView entry;
    if (!btf.enum_value(view, i, entry)) {
      err = "corrupt enum value record";
      return false;
    }
    if (entry.name == name) {
      if (found_exact) {
        exact_ambiguous = true;
      } else {
        found_exact = true;
        exact_value = entry.value;
      }
    } else if (names_match(entry.name, name)) {
      if (found_flavor) {
        flavor_ambiguous = true;
      } else {
        found_flavor = true;
        flavor_value = entry.value;
      }
    }
  }
  if (found_exact) {
    if (exact_ambiguous) {
      ambiguous = true;
      return true;
    }
    found = true;
    value = exact_value;
    return true;
  }
  if (found_flavor) {
    if (flavor_ambiguous) {
      ambiguous = true;
      return true;
    }
    found = true;
    value = flavor_value;
    return true;
  }
  return true;
}

inline bool compute_enumval_relocation(const Btf& local, const Btf& target,
                                       uint32_t root_type_id,
                                       const CoreAccessor& accessor,
                                       CoreReloResult& result) {
  if (accessor.indices.empty()) {
    return relocation_error(result, "ENUMVAL_VALUE needs an enum index");
  }

  uint32_t local_enum_id = root_type_id;
  uint32_t value_index = accessor.indices.back();
  std::vector<uint32_t> prefix(accessor.indices.begin(), accessor.indices.end() - 1);

  uint32_t resolved_root = 0;
  if (!local.resolve_modifiers(root_type_id, resolved_root)) {
    return relocation_error(result, "cannot resolve local enum type");
  }
  TypeView local_root_view;
  if (!local.type(resolved_root, local_root_view)) {
    return relocation_error(result, "invalid local enum type");
  }

  bool direct_enum = is_enum_kind(local_root_view.kind);
  LocalFieldPath prefix_path;
  if (!direct_enum) {
    if (prefix.empty()) {
      return relocation_error(result,
                              "ENUMVAL_VALUE root is not an enum and has no path");
    }
    if (!build_local_field_path(local, root_type_id, prefix, prefix_path,
                                result.error)) {
      return relocation_error(result, result.error);
    }
    uint32_t final_resolved = 0;
    TypeView final_view;
    if (!local.resolve_modifiers(prefix_path.final_type_id, final_resolved) ||
        !local.type(final_resolved, final_view) || !is_enum_kind(final_view.kind)) {
      return relocation_error(result, "ENUMVAL_VALUE path does not end in an enum");
    }
    local_enum_id = prefix_path.final_type_id;
    result.local_bit_offset = prefix_path.bit_offset;
  } else {
    const bool plain_index = accessor.indices.size() == 1;
    const bool rooted_index = accessor.indices.size() == 2 &&
                              accessor.indices[0] == 0;
    if (!plain_index && !rooted_index) {
      return relocation_error(result,
                              "ENUMVAL_VALUE on an enum expects one value index");
    }
    local_enum_id = root_type_id;
  }

  uint32_t local_enum_resolved = 0;
  TypeView local_enum;
  if (!local.resolve_modifiers(local_enum_id, local_enum_resolved) ||
      !local.type(local_enum_resolved, local_enum)) {
    return relocation_error(result, "invalid local enum type");
  }
  EnumValueView local_value;
  if (!local.enum_value(local_enum, value_index, local_value)) {
    return relocation_error(result, "local enum value index is out of range");
  }
  result.local_root_id = local_enum_resolved;

  // Locate the target enum location.
  std::vector<uint32_t> target_enums;
  std::string err;
  if (direct_enum) {
    std::vector<uint32_t> roots;
    if (!find_target_roots(local, local_enum_id, target, roots, err)) {
      return relocation_error(result, err);
    }
    for (const uint32_t root : roots) {
      uint32_t resolved = 0;
      TypeView view;
      if (!target.resolve_modifiers(root, resolved) || !target.type(resolved, view)) {
        return relocation_error(result, "invalid target enum type");
      }
      if (is_enum_kind(view.kind) && types_compatible(local, local_enum_id, target, root)) {
        target_enums.push_back(resolved);
      }
    }
  } else {
    std::vector<uint32_t> roots;
    if (!find_target_roots(local, root_type_id, target, roots, err)) {
      return relocation_error(result, err);
    }
    for (const uint32_t root : roots) {
      TargetFieldPath path;
      const MatchOutcome outcome =
          match_target_field(local, prefix_path, target, root, path, err);
      if (outcome == MatchOutcome::Error) {
        return relocation_error(result, err);
      }
      if (outcome == MatchOutcome::Ambiguous) {
        return relocation_error(result, err);
      }
      if (outcome == MatchOutcome::Matched) {
        uint32_t resolved = 0;
        TypeView view;
        if (!target.resolve_modifiers(path.type_id, resolved) ||
            !target.type(resolved, view)) {
          return relocation_error(result, "invalid target enum type");
        }
        if (is_enum_kind(view.kind)) {
          target_enums.push_back(resolved);
          result.target_bit_offset = path.bit_offset;
        }
      }
    }
  }

  if (target_enums.empty()) {
    if (result.kind == CoreReloKind::FieldExists) {
      result.ok = true;
      result.value = 0;
      return true;
    }
    return relocation_error(result, "target enum '" +
                                        std::string(strip_flavor(local_enum.name)) +
                                        "' was not found");
  }

  uint32_t found_count = 0;
  int64_t found_value = 0;
  uint32_t found_enum = 0;
  bool any_ambiguous = false;
  for (const uint32_t enum_id : target_enums) {
    bool found = false;
    bool ambiguous = false;
    int64_t value = 0;
    if (!find_enum_value(target, enum_id, local_value.name, found, value, ambiguous,
                         err)) {
      return relocation_error(result, err);
    }
    if (ambiguous) {
      any_ambiguous = true;
      continue;
    }
    if (found) {
      ++found_count;
      found_value = value;
      found_enum = enum_id;
    }
  }
  if (any_ambiguous || found_count > 1) {
    return relocation_error(result, "ambiguous target enum value match");
  }
  if (found_count == 0) {
    if (result.kind == CoreReloKind::FieldExists) {
      result.ok = true;
      result.value = 0;
      return true;
    }
    return relocation_error(result, "target enum value '" +
                                        std::string(local_value.name) +
                                        "' was not found");
  }

  result.target_root_id = found_enum;
  result.field_exists = true;
  result.is_signed = true;
  result.ok = true;
  result.value = i64_as_u64(found_value);
  uint32_t enum_bits = 0;
  if (type_bit_size(target, found_enum, enum_bits, result.error)) {
    result.field_bit_size = enum_bits;
    result.byte_size = enum_bits / 8u;
  }
  return true;
}

inline bool compute_relocation(const Btf& local, const Btf& target,
                               uint32_t root_type_id, std::string_view accessor_text,
                               CoreReloKind kind, CoreReloResult& result) {
  result = CoreReloResult();
  result.kind = kind;
  result.local_root_id = root_type_id;

  if (!local.valid()) {
    return relocation_error(result, "local BTF is invalid: " + local.error());
  }
  if (!target.valid()) {
    return relocation_error(result, "target BTF is invalid: " + target.error());
  }

  CoreAccessor accessor;
  if (!parse_core_accessor(accessor_text, accessor, result.error)) {
    return relocation_error(result, result.error);
  }

  if (kind == CoreReloKind::EnumvalValue) {
    return compute_enumval_relocation(local, target, root_type_id, accessor, result);
  }
  return compute_field_relocation(local, target, root_type_id, accessor, kind,
                                  result);
}

// ---------------------------------------------------------------------------
// eBPF instruction patching
// ---------------------------------------------------------------------------

struct BpfInsn {
  uint8_t code;
  uint8_t dst_src;
  int16_t off;
  int32_t imm;
};

static_assert(sizeof(BpfInsn) == 8, "BPF instruction must be exactly 8 bytes");

inline BpfInsn load_bpf_insn(uint64_t word) noexcept {
  BpfInsn insn;
  std::memcpy(&insn, &word, sizeof(insn));
  return insn;
}

inline uint64_t store_bpf_insn(const BpfInsn& insn) noexcept {
  uint64_t word = 0;
  std::memcpy(&word, &insn, sizeof(word));
  return word;
}

inline uint8_t bpf_class(uint8_t code) noexcept {
  return static_cast<uint8_t>(code & 0x07u);
}

inline uint8_t bpf_op(uint8_t code) noexcept {
  return static_cast<uint8_t>(code & 0xF0u);
}

inline constexpr uint8_t kClassLd = 0x00;
inline constexpr uint8_t kClassLdx = 0x01;
inline constexpr uint8_t kClassSt = 0x02;
inline constexpr uint8_t kClassStx = 0x03;
inline constexpr uint8_t kClassAlu = 0x04;
inline constexpr uint8_t kClassJmp = 0x05;
inline constexpr uint8_t kClassJmp32 = 0x06;
inline constexpr uint8_t kClassAlu64 = 0x07;
inline constexpr uint8_t kCodeLdImm64 = 0x18;

enum class PatchStatus : uint8_t {
  Ok = 0,
  InvalidResult = 1,
  InvalidInstructionIndex = 2,
  OffsetOutOfRange = 3,
  ImmediateOutOfRange = 4,
  MissingSecondSlot = 5,
  BadSecondSlot = 6,
  UnsupportedInstruction = 7,
};

inline const char* patch_status_name(PatchStatus status) noexcept {
  switch (status) {
    case PatchStatus::Ok:
      return "Ok";
    case PatchStatus::InvalidResult:
      return "InvalidResult";
    case PatchStatus::InvalidInstructionIndex:
      return "InvalidInstructionIndex";
    case PatchStatus::OffsetOutOfRange:
      return "OffsetOutOfRange";
    case PatchStatus::ImmediateOutOfRange:
      return "ImmediateOutOfRange";
    case PatchStatus::MissingSecondSlot:
      return "MissingSecondSlot";
    case PatchStatus::BadSecondSlot:
      return "BadSecondSlot";
    case PatchStatus::UnsupportedInstruction:
      return "UnsupportedInstruction";
  }
  return "?";
}

inline bool patch_bpf_instruction(uint64_t* words, size_t word_count,
                                  size_t insn_index,
                                  const CoreReloResult& result,
                                  PatchStatus& status) {
  status = PatchStatus::Ok;
  if (!result.ok) {
    status = PatchStatus::InvalidResult;
    return false;
  }
  if (words == nullptr || insn_index >= word_count) {
    status = PatchStatus::InvalidInstructionIndex;
    return false;
  }

  BpfInsn insn = load_bpf_insn(words[insn_index]);
  const uint8_t cls = bpf_class(insn.code);

  if (result.kind == CoreReloKind::FieldByteOffset &&
      (cls == kClassLdx || cls == kClassStx || cls == kClassSt)) {
    if (result.value >
        static_cast<uint64_t>(std::numeric_limits<int16_t>::max())) {
      status = PatchStatus::OffsetOutOfRange;
      return false;
    }
    insn.off = static_cast<int16_t>(result.value);
    words[insn_index] = store_bpf_insn(insn);
    return true;
  }

  if (insn.code == kCodeLdImm64) {
    if (insn_index + 1 >= word_count) {
      status = PatchStatus::MissingSecondSlot;
      return false;
    }
    BpfInsn second = load_bpf_insn(words[insn_index + 1]);
    if (second.code != 0) {
      status = PatchStatus::BadSecondSlot;
      return false;
    }
    const uint32_t low = static_cast<uint32_t>(result.value & 0xFFFFFFFFu);
    const uint32_t high = static_cast<uint32_t>(result.value >> 32u);
    insn.imm = u32_as_i32(low);
    second.imm = u32_as_i32(high);
    words[insn_index] = store_bpf_insn(insn);
    words[insn_index + 1] = store_bpf_insn(second);
    return true;
  }

  if (cls == kClassAlu || cls == kClassAlu64) {
    // ALU immediates are 32-bit.  Accept values whose upper 32 bits are either
    // all zero or a sign extension of a negative 32-bit immediate.
    const uint64_t upper = result.value >> 32u;
    if (upper != 0 && upper != 0xFFFFFFFFu) {
      status = PatchStatus::ImmediateOutOfRange;
      return false;
    }
    if ((result.kind == CoreReloKind::FieldLshiftU64 ||
         result.kind == CoreReloKind::FieldRshiftU64) &&
        result.value > 63u) {
      status = PatchStatus::ImmediateOutOfRange;
      return false;
    }
    insn.imm = u32_as_i32(static_cast<uint32_t>(result.value & 0xFFFFFFFFu));
    words[insn_index] = store_bpf_insn(insn);
    return true;
  }

  status = PatchStatus::UnsupportedInstruction;
  return false;
}

inline bool relocate_bpf_instruction(const Btf& local, const Btf& target,
                                     uint32_t root_type_id,
                                     std::string_view accessor_text,
                                     CoreReloKind kind, uint64_t* words,
                                     size_t word_count, size_t insn_index,
                                     CoreReloResult& result) {
  if (!compute_relocation(local, target, root_type_id, accessor_text, kind,
                          result)) {
    return false;
  }
  PatchStatus status = PatchStatus::Ok;
  if (!patch_bpf_instruction(words, word_count, insn_index, result, status)) {
    result.ok = false;
    result.error = std::string("failed to patch BPF instruction: ") +
                   patch_status_name(status);
    return false;
  }
  return true;
}

}  // namespace btfcore

#endif  // BTF_CORE_BTF_CORE_HPP
