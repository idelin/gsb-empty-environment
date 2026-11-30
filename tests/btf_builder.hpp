#ifndef BTF_CORE_TESTS_BTF_BUILDER_HPP
#define BTF_CORE_TESTS_BTF_BUILDER_HPP

#include "btf_core.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace btf_test {

struct MemberSpec {
  std::string name;
  uint32_t type_id = 0;
  uint32_t bit_offset = 0;
  uint32_t bitfield_size = 0;
};

struct EnumSpec {
  std::string name;
  int64_t value = 0;
};

class BtfBuilder {
 public:
  explicit BtfBuilder(btfcore::ByteOrder order = btfcore::ByteOrder::Little)
      : order_(order), strtab_(1, '\0') {}

  uint32_t add_int(std::string_view name, uint32_t size, bool is_signed,
                   bool is_char = false, bool is_bool = false) {
    uint32_t encoding = 0;
    if (is_signed) {
      encoding |= 0x01u;
    }
    if (is_char) {
      encoding |= 0x02u;
    }
    if (is_bool) {
      encoding |= 0x04u;
    }
    std::vector<uint8_t> extra;
    const uint32_t data = (encoding << 24u) | (size * 8u);
    put_u32(extra, data);
    return add_type(name, btfcore::BtfKind::Int, false, 0, size, std::move(extra));
  }

  uint32_t add_ptr(std::string_view name, uint32_t target_type) {
    return add_type(name, btfcore::BtfKind::Ptr, false, 0, target_type, {});
  }

  uint32_t add_array(std::string_view name, uint32_t elem_type,
                     uint32_t index_type, uint32_t nelems) {
    std::vector<uint8_t> extra;
    put_u32(extra, elem_type);
    put_u32(extra, index_type);
    put_u32(extra, nelems);
    return add_type(name, btfcore::BtfKind::Array, false, 0, 0, std::move(extra));
  }

  uint32_t add_struct(std::string_view name, uint32_t size,
                      const std::vector<MemberSpec>& members) {
    return add_composite(name, btfcore::BtfKind::Struct, size, members);
  }

  uint32_t add_union(std::string_view name, uint32_t size,
                     const std::vector<MemberSpec>& members) {
    return add_composite(name, btfcore::BtfKind::Union, size, members);
  }

  uint32_t add_enum(std::string_view name, uint32_t size,
                    const std::vector<EnumSpec>& values) {
    std::vector<uint8_t> extra;
    for (const EnumSpec& value : values) {
      put_u32(extra, add_string(value.name));
      const uint32_t raw = static_cast<uint32_t>(static_cast<int32_t>(value.value));
      put_u32(extra, raw);
    }
    return add_type(name, btfcore::BtfKind::Enum, false,
                    static_cast<uint32_t>(values.size()), size, std::move(extra));
  }

  uint32_t add_enum64(std::string_view name, uint32_t size,
                      const std::vector<EnumSpec>& values) {
    std::vector<uint8_t> extra;
    for (const EnumSpec& value : values) {
      put_u32(extra, add_string(value.name));
      const uint64_t raw = static_cast<uint64_t>(value.value);
      put_u32(extra, static_cast<uint32_t>(raw & 0xFFFFFFFFu));
      put_u32(extra, static_cast<uint32_t>(raw >> 32u));
    }
    return add_type(name, btfcore::BtfKind::Enum64, false,
                    static_cast<uint32_t>(values.size()), size, std::move(extra));
  }

  uint32_t add_fwd(std::string_view name, bool is_union) {
    return add_type(name, btfcore::BtfKind::Fwd, is_union, 0, 0, {});
  }

  uint32_t add_typedef(std::string_view name, uint32_t target_type) {
    return add_type(name, btfcore::BtfKind::Typedef, false, 0, target_type, {});
  }

  uint32_t add_const(std::string_view name, uint32_t target_type) {
    return add_type(name, btfcore::BtfKind::Const, false, 0, target_type, {});
  }

  uint32_t add_volatile(std::string_view name, uint32_t target_type) {
    return add_type(name, btfcore::BtfKind::Volatile, false, 0, target_type, {});
  }

  uint32_t add_restrict(std::string_view name, uint32_t target_type) {
    return add_type(name, btfcore::BtfKind::Restrict, false, 0, target_type, {});
  }

  uint32_t add_float(std::string_view name, uint32_t size) {
    return add_type(name, btfcore::BtfKind::Float, false, 0, size, {});
  }

  std::vector<uint8_t> build() const {
    std::vector<uint8_t> type_bytes;
    for (const TypeRecord& record : types_) {
      put_u32(type_bytes, record.name_off);
      put_u32(type_bytes, record.info);
      put_u32(type_bytes, record.size_or_type);
      type_bytes.insert(type_bytes.end(), record.extra.begin(), record.extra.end());
    }

    const uint32_t type_len = static_cast<uint32_t>(type_bytes.size());
    const uint32_t str_len = static_cast<uint32_t>(strtab_.size());

    std::vector<uint8_t> out;
    out.reserve(24u + type_bytes.size() + strtab_.size());
    put_u16(out, btfcore::kBtfMagic);
    out.push_back(1);
    out.push_back(0);
    put_u32(out, 24);
    put_u32(out, 0);
    put_u32(out, type_len);
    put_u32(out, type_len);
    put_u32(out, str_len);
    out.insert(out.end(), type_bytes.begin(), type_bytes.end());
    out.insert(out.end(), strtab_.begin(), strtab_.end());
    return out;
  }

  uint32_t type_count() const { return static_cast<uint32_t>(types_.size()); }

 private:
  struct TypeRecord {
    uint32_t name_off = 0;
    uint32_t info = 0;
    uint32_t size_or_type = 0;
    std::vector<uint8_t> extra;
  };

  uint32_t add_composite(std::string_view name, btfcore::BtfKind kind,
                         uint32_t size,
                         const std::vector<MemberSpec>& members) {
    bool kflag = false;
    for (const MemberSpec& member : members) {
      if (member.bitfield_size != 0) {
        kflag = true;
      }
    }
    std::vector<uint8_t> extra;
    for (const MemberSpec& member : members) {
      put_u32(extra, add_string(member.name));
      put_u32(extra, member.type_id);
      uint32_t raw = member.bit_offset;
      if (kflag) {
        raw = ((member.bitfield_size & 0xFFu) << 24u) |
              (member.bit_offset & 0x00FFFFFFu);
      }
      put_u32(extra, raw);
    }
    return add_type(name, kind, kflag,
                    static_cast<uint32_t>(members.size()), size,
                    std::move(extra));
  }

  uint32_t add_type(std::string_view name, btfcore::BtfKind kind, bool kflag,
                    uint32_t vlen, uint32_t size_or_type,
                    std::vector<uint8_t> extra) {
    TypeRecord record;
    record.name_off = add_string(name);
    record.info = (static_cast<uint32_t>(kind) << 24u) |
                  (kflag ? 0x80000000u : 0u) | (vlen & 0xFFFFu);
    record.size_or_type = size_or_type;
    record.extra = std::move(extra);
    types_.push_back(std::move(record));
    return static_cast<uint32_t>(types_.size());
  }

  uint32_t add_string(std::string_view text) {
    if (text.empty()) {
      return 0;
    }
    const uint32_t offset = static_cast<uint32_t>(strtab_.size());
    strtab_.append(text.data(), text.size());
    strtab_.push_back('\0');
    return offset;
  }

  void put_u16(std::vector<uint8_t>& out, uint16_t value) const {
    if (order_ == btfcore::ByteOrder::Little) {
      out.push_back(static_cast<uint8_t>(value & 0xFFu));
      out.push_back(static_cast<uint8_t>((value >> 8u) & 0xFFu));
    } else {
      out.push_back(static_cast<uint8_t>((value >> 8u) & 0xFFu));
      out.push_back(static_cast<uint8_t>(value & 0xFFu));
    }
  }

  void put_u32(std::vector<uint8_t>& out, uint32_t value) const {
    if (order_ == btfcore::ByteOrder::Little) {
      out.push_back(static_cast<uint8_t>(value & 0xFFu));
      out.push_back(static_cast<uint8_t>((value >> 8u) & 0xFFu));
      out.push_back(static_cast<uint8_t>((value >> 16u) & 0xFFu));
      out.push_back(static_cast<uint8_t>((value >> 24u) & 0xFFu));
    } else {
      out.push_back(static_cast<uint8_t>((value >> 24u) & 0xFFu));
      out.push_back(static_cast<uint8_t>((value >> 16u) & 0xFFu));
      out.push_back(static_cast<uint8_t>((value >> 8u) & 0xFFu));
      out.push_back(static_cast<uint8_t>(value & 0xFFu));
    }
  }

  btfcore::ByteOrder order_;
  std::string strtab_;
  std::vector<TypeRecord> types_;
};

}  // namespace btf_test

#endif  // BTF_CORE_TESTS_BTF_BUILDER_HPP
