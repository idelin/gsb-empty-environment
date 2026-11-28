#ifndef MACHO_AUDIT_TEST_IMAGE_BUILDER_H
#define MACHO_AUDIT_TEST_IMAGE_BUILDER_H

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace macho_audit_test {

struct ImageConfig {
  uint32_t cpu_type = 0x0100000cu;
  bool include_data_segment = true;
  bool include_function_starts = true;
  bool include_dice = false;
  bool include_main = true;
  bool include_encryption = false;
    uint32_t cryptid = 0u;
    uint32_t cryptoff = 0x4000u; // absolute file offset of __TEXT
    uint32_t cryptsize = 0x4000u;
  uint32_t text_size = 0x4000u;
  std::vector<uint8_t> fs_blob;
  std::vector<uint8_t> dice_blob;

  ImageConfig() = default;
};

// Minimal in-memory 64-bit Mach-O builder used to synthesize both valid and
// deliberately malformed images without any external toolchain dependency.
class ImageBuilder {
public:
  static constexpr uint32_t LC_SEGMENT_64 = 0x19u;
  static constexpr uint32_t LC_MAIN = 0x80000028u;
  static constexpr uint32_t LC_FUNCTION_STARTS = 0x26u;
  static constexpr uint32_t LC_DATA_IN_CODE = 0x29u;
  static constexpr uint32_t LC_ENCRYPTION_INFO_64 = 0x2cu;

  static constexpr uint32_t S_ATTR_PURE_INSTRUCTIONS = 0x80000000u;
  static constexpr uint32_t S_ATTR_SOME_INSTRUCTIONS = 0x00000400u;
  static constexpr uint32_t S_ZEROFILL = 0x01u;

  static constexpr uint32_t VM_PROT_R = 0x01u;
  static constexpr uint32_t VM_PROT_W = 0x02u;
  static constexpr uint32_t VM_PROT_X = 0x04u;

  static constexpr uint32_t MH_EXECUTE = 0x02u;
  static constexpr uint32_t MH_MAGIC_64 = 0xfeedfacfu;
  static constexpr uint32_t CPU_ARM64 = 0x0100000cu;
  static constexpr uint32_t CPU_X86_64 = 0x01000007u;

  static constexpr uint64_t TEXT_VM = 0x100000000ull;
  static constexpr uint64_t TEXT_FILE = 0x4000ull;
  static constexpr uint64_t PAGE = 0x4000ull;
  static constexpr uint32_t SECTION_CODE_SIZE = 0x100u;

  explicit ImageBuilder(ImageConfig config = {}) : cfg_(std::move(config)) {
    arm64_ = (cfg_.cpu_type == CPU_ARM64);
    build();
  }

  const std::vector<uint8_t>& bytes() const { return buf_; }
  std::vector<uint8_t>& mutable_bytes() { return buf_; }

  uint64_t text_vm() const { return TEXT_VM; }
  uint64_t text_file() const { return TEXT_FILE; }
  uint64_t text_section_off() const { return TEXT_FILE + head_pad_; }
  uint64_t text_section_vm() const { return TEXT_VM + head_pad_; }
  uint64_t data_file() const { return TEXT_FILE + cfg_.text_size; }
  uint64_t linkedit_file() const {
    return data_file() + (cfg_.include_data_segment ? PAGE : 0ull);
  }

  std::vector<uint64_t> function_vms() const {
    std::vector<uint64_t> result;
    for (uint32_t off : function_offsets_) {
      result.push_back(TEXT_VM + off);
    }
    return result;
  }

  uint64_t first_function_vm() const {
    return TEXT_VM + function_offsets_[0];
  }

  void patch_u32(std::size_t off, uint32_t value) {
    for (int i = 0; i < 4; ++i) {
      buf_[off + static_cast<std::size_t>(i)] =
          static_cast<uint8_t>((value >> (i * 8)) & 0xffu);
    }
  }

  void patch_u64(std::size_t off, uint64_t value) {
    for (int i = 0; i < 8; ++i) {
      buf_[off + static_cast<std::size_t>(i)] =
          static_cast<uint8_t>((value >> (i * 8)) & 0xffu);
    }
  }

  void patch_u16(std::size_t off, uint16_t value) {
    buf_[off] = static_cast<uint8_t>(value & 0xffu);
    buf_[off + 1u] = static_cast<uint8_t>((value >> 8) & 0xffu);
  }

  std::size_t fs_dataoff_slot() const { return fs_dataoff_slot_; }
  std::size_t fs_datasize_slot() const { return fs_datasize_slot_; }
  std::size_t dice_dataoff_slot() const { return dice_dataoff_slot_; }
  std::size_t dice_datasize_slot() const { return dice_datasize_slot_; }
  std::size_t main_entryoff_slot() const { return main_entryoff_slot_; }
  std::size_t fs_payload() const { return fs_payload_; }
  std::size_t dice_payload() const { return dice_payload_; }

  static std::vector<uint8_t> uleb(uint64_t value) {
    std::vector<uint8_t> out;
    do {
      uint8_t byte = static_cast<uint8_t>(value & 0x7fu);
      value >>= 7;
      if (value != 0u) {
        byte |= 0x80u;
      }
      out.push_back(byte);
    } while (value != 0u);
    return out;
  }

  static std::vector<uint8_t> dice_entry(uint32_t offset, uint16_t length,
                                         uint16_t kind) {
    std::vector<uint8_t> out(8u, 0u);
    for (int i = 0; i < 4; ++i) {
      out[static_cast<std::size_t>(i)] =
          static_cast<uint8_t>((offset >> (i * 8)) & 0xffu);
    }
    out[4] = static_cast<uint8_t>(length & 0xffu);
    out[5] = static_cast<uint8_t>((length >> 8) & 0xffu);
    out[6] = static_cast<uint8_t>(kind & 0xffu);
    out[7] = static_cast<uint8_t>((kind >> 8) & 0xffu);
    return out;
  }

private:
  ImageConfig cfg_;
  bool arm64_ = true;
  std::vector<uint8_t> buf_;
  uint32_t head_pad_ = 0x10u;
  std::vector<uint32_t> function_offsets_;
  std::size_t fs_dataoff_slot_ = 0;
  std::size_t fs_datasize_slot_ = 0;
  std::size_t dice_dataoff_slot_ = 0;
  std::size_t dice_datasize_slot_ = 0;
  std::size_t main_entryoff_slot_ = 0;
  std::size_t fs_payload_ = 0;
  std::size_t dice_payload_ = 0;

  void put_u16(uint16_t v) {
    buf_.push_back(static_cast<uint8_t>(v & 0xffu));
    buf_.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
  }
  void put_u32(uint32_t v) {
    for (int i = 0; i < 4; ++i) {
      buf_.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xffu));
    }
  }
  void put_u64(uint64_t v) {
    for (int i = 0; i < 8; ++i) {
      buf_.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xffu));
    }
  }
  void put_name(const char* name) {
    char raw[16] = {0};
    std::strncpy(raw, name, 15);
    for (char c : raw) {
      buf_.push_back(static_cast<uint8_t>(c));
    }
  }
  void pad_to(std::size_t target) {
    while (buf_.size() < target) {
      buf_.push_back(0u);
    }
  }

  void build();
};

} // namespace macho_audit_test

#endif // MACHO_AUDIT_TEST_IMAGE_BUILDER_H
