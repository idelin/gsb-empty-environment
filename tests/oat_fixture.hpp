#ifndef OAT_AUDIT_TESTS_OAT_FIXTURE_HPP_
#define OAT_AUDIT_TESTS_OAT_FIXTURE_HPP_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace oat_test {

constexpr std::uint64_t kFileSize = 0x4200;
constexpr std::uint64_t kElfHeaderOffset = 0;
constexpr std::uint64_t kProgramHeaderOffset = 0x40;
constexpr std::uint64_t kSectionHeaderOffset = 0x4080;
constexpr std::uint64_t kDynstrOffset = 0x200;
constexpr std::uint64_t kDynsymOffset = 0x240;
constexpr std::uint64_t kShstrtabOffset = 0x2a0;
constexpr std::uint64_t kOatdataOffset = 0x1000;
constexpr std::uint64_t kOatexecOffset = 0x3000;
constexpr std::uint64_t kOatlastwordOffset = 0x4000;
constexpr std::uint64_t kOatHeaderOffset = kOatdataOffset;
constexpr std::uint64_t kKeyValueStoreOffset =
    kOatHeaderOffset + 76U;
constexpr std::uint64_t kClassArrayBase = 0x1100;
constexpr std::uint64_t kClassRecordBase = 0x1120;
constexpr std::uint64_t kDexBase0 = 0x1200;
constexpr std::uint64_t kDexBase1 = 0x1400;

struct DexConfig {
  std::string location = "classes.dex";
  std::string version = "035";
  std::uint32_t dex_offset = 0x200;
  std::uint32_t dex_size = 0x100;
  std::uint32_t class_count = 1;
  std::uint32_t methods_in_dex = 1;
  std::uint16_t class_status = 10;
  std::uint16_t class_type = 1;
  std::uint32_t bitmap_size = 4;
  std::uint32_t bitmap = 1;
  std::vector<std::uint32_t> code_offsets{0x2004};
};

struct FixtureConfig {
  std::vector<DexConfig> dexes;
  std::string compiler_filter = "speed";
  bool duplicate_compiler_filter = false;
  std::vector<std::pair<std::string, std::string>> extra_key_values;
  bool writable_text_section = false;
  bool writable_text_segment = false;

  FixtureConfig();
};

struct FixtureLayout {
  std::uint64_t dex_table_offset = 0;
  std::array<std::uint64_t, 2> locations{};
  std::array<std::uint64_t, 2> class_arrays{};
  std::array<std::uint64_t, 2> class_records{};
  std::array<std::uint64_t, 2> dex_offsets{};
};

struct Fixture {
  std::vector<std::uint8_t> image;
  FixtureLayout layout;
};

[[nodiscard]] Fixture BuildFixture(const FixtureConfig& config);

void WriteU16(std::vector<std::uint8_t>& image, std::uint64_t offset,
              std::uint16_t value);
void WriteU32(std::vector<std::uint8_t>& image, std::uint64_t offset,
              std::uint32_t value);
void WriteU64(std::vector<std::uint8_t>& image, std::uint64_t offset,
              std::uint64_t value);
[[nodiscard]] std::uint16_t ReadU16(const std::vector<std::uint8_t>& image,
                                    std::uint64_t offset);
[[nodiscard]] std::uint32_t ReadU32(const std::vector<std::uint8_t>& image,
                                    std::uint64_t offset);

}  // namespace oat_test

#endif  // OAT_AUDIT_TESTS_OAT_FIXTURE_HPP_
