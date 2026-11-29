#ifndef AUDIT_GUARD_RULE_BUILDER_H
#define AUDIT_GUARD_RULE_BUILDER_H

#include "audit_guard/audit_guard.h"

#include <cstring>
#include <stdexcept>
#include <vector>

namespace ag_test {

// 按内核线格式构造单条 audit_rule_data 记录，测试中可精确制造畸形输入。
class RuleBuilder {
public:
  RuleBuilder(uint32_t flags, uint32_t action) {
    blob_.assign(audit_guard::AUDIT_RULE_HEADER_SIZE, 0U);
    put32(0, flags);
    put32(4, action);
  }

  RuleBuilder& syscall(uint32_t nr) {
    if (nr >= audit_guard::AUDIT_BITMAP_BITS) {
      throw std::runtime_error("syscall nr out of bitmap range");
    }
    std::size_t off = 12 + (nr / 32U) * 4U;
    uint32_t word = get32(off);
    word |= 1U << (nr % 32U);
    put32(off, word);
    return *this;
  }

  RuleBuilder& numeric_field(uint32_t field, uint32_t op, uint32_t value) {
    ensure_slot();
    std::size_t slot = field_count_;
    put32(268 + slot * 4U, field);
    put32(524 + slot * 4U, value);
    put32(780 + slot * 4U, op);
    ++field_count_;
    put32(8, field_count_);
    return *this;
  }

  // 字符串字段：value 即切片字节数，内容按 fields 顺序追加进 buf。
  RuleBuilder& string_field(uint32_t field, uint32_t op,
                            const std::vector<uint8_t>& slice) {
    ensure_slot();
    strings_.insert(strings_.end(), slice.begin(), slice.end());
    std::size_t slot = field_count_;
    put32(268 + slot * 4U, field);
    put32(524 + slot * 4U, static_cast<uint32_t>(slice.size()));
    put32(780 + slot * 4U, op);
    ++field_count_;
    put32(8, field_count_);
    return *this;
  }

  RuleBuilder& string_field(uint32_t field, uint32_t op,
                            const std::string& text, bool nul_terminated) {
    std::vector<uint8_t> slice(text.begin(), text.end());
    if (nul_terminated) {
      slice.push_back(0U);
    }
    return string_field(field, op, slice);
  }

  // 直接篡改某个槽位（用于制造未使用槽位非零等畸形输入）
  RuleBuilder& raw_slot(uint32_t slot, uint32_t field, uint32_t value,
                        uint32_t op) {
    put32(268 + slot * 4U, field);
    put32(524 + slot * 4U, value);
    put32(780 + slot * 4U, op);
    return *this;
  }

  RuleBuilder& raw_header_u32(std::size_t offset, uint32_t value) {
    put32(offset, value);
    return *this;
  }

  RuleBuilder& append_hidden_bytes(const std::vector<uint8_t>& bytes) {
    hidden_.insert(hidden_.end(), bytes.begin(), bytes.end());
    return *this;
  }

  std::vector<uint8_t> build() const {
    std::vector<uint8_t> out = blob_;
    out.insert(out.end(), strings_.begin(), strings_.end());
    put32_vec(out, 1036,
              static_cast<uint32_t>(strings_.size() + hidden_.size()));
    out.insert(out.end(), hidden_.begin(), hidden_.end());
    return out;
  }

private:
  void ensure_slot() const {
    if (field_count_ >= audit_guard::AUDIT_RULE_SLOTS) {
      throw std::runtime_error("field slot overflow");
    }
  }

  void put32(std::size_t off, uint32_t value) { put32_vec(blob_, off, value); }

  static void put32_vec(std::vector<uint8_t>& vec, std::size_t off,
                        uint32_t value) {
    vec[off] = static_cast<uint8_t>(value & 0xFFU);
    vec[off + 1] = static_cast<uint8_t>((value >> 8) & 0xFFU);
    vec[off + 2] = static_cast<uint8_t>((value >> 16) & 0xFFU);
    vec[off + 3] = static_cast<uint8_t>((value >> 24) & 0xFFU);
  }

  uint32_t get32(std::size_t off) const {
    return static_cast<uint32_t>(blob_[off]) |
           (static_cast<uint32_t>(blob_[off + 1]) << 8) |
           (static_cast<uint32_t>(blob_[off + 2]) << 16) |
           (static_cast<uint32_t>(blob_[off + 3]) << 24);
  }

  std::vector<uint8_t> blob_;
  std::vector<uint8_t> strings_;
  std::vector<uint8_t> hidden_;
  uint32_t field_count_ = 0;
};

inline std::vector<uint8_t> concat(std::vector<uint8_t> head,
                                   const std::vector<uint8_t>& tail) {
  head.insert(head.end(), tail.begin(), tail.end());
  return head;
}

} // namespace ag_test

#endif // AUDIT_GUARD_RULE_BUILDER_H
