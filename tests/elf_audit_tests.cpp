#include "elf_audit/elf_audit.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr std::uint64_t kBaseAddress = 0x400000ULL;
constexpr std::uint32_t kPtLoad = 1;
constexpr std::uint32_t kPtDynamic = 2;
constexpr std::uint32_t kGnuBucketCount = 4;
constexpr std::uint32_t kSysvBucketCount = 5;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& message) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::cerr << "FAIL: " << message << '\n';
  }
}

std::uint32_t djb_hash(const std::string& name) {
  std::uint32_t hash = 5381U;
  for (const char character : name) {
    hash = hash * 33U +
           static_cast<std::uint32_t>(static_cast<unsigned char>(character));
  }
  return hash;
}

std::size_t align_up(std::size_t value, std::size_t alignment) {
  return ((value + alignment - 1U) / alignment) * alignment;
}

void put_u8(std::vector<std::uint8_t>& bytes, std::size_t offset,
            std::uint8_t value) {
  bytes[offset] = value;
}

void put_u16(std::vector<std::uint8_t>& bytes, std::size_t offset,
             std::uint16_t value) {
  for (std::size_t i = 0; i < 2; ++i) {
    bytes[offset + i] =
        static_cast<std::uint8_t>((value >> (8U * i)) & 0xffU);
  }
}

void put_u32(std::vector<std::uint8_t>& bytes, std::size_t offset,
             std::uint32_t value) {
  for (std::size_t i = 0; i < 4; ++i) {
    bytes[offset + i] =
        static_cast<std::uint8_t>((value >> (8U * i)) & 0xffU);
  }
}

void put_u64(std::vector<std::uint8_t>& bytes, std::size_t offset,
             std::uint64_t value) {
  for (std::size_t i = 0; i < 8; ++i) {
    bytes[offset + i] =
        static_cast<std::uint8_t>((value >> (8U * i)) & 0xffU);
  }
}

std::uint32_t get_u32(const std::vector<std::uint8_t>& bytes,
                      std::size_t offset) {
  std::uint32_t value = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    value |= static_cast<std::uint32_t>(bytes[offset + i]) << (8U * i);
  }
  return value;
}

struct SymbolSpec {
  std::string name;
  std::uint8_t binding{0};
  std::uint8_t type{0};
  std::uint8_t other{0};
  std::uint16_t shndx{0};
};

struct Image {
  std::vector<std::uint8_t> bytes;
  std::vector<std::string> names;
  std::uint32_t nsyms{0};
  std::uint32_t symoffset{0};
  std::size_t dynsym_offset{0};
  std::size_t dynstr_offset{0};
  std::size_t dynstr_size{0};
  std::size_t versym_offset{0};
  std::size_t gnu_hash_offset{0};
  std::size_t gnu_bloom_offset{0};
  std::size_t gnu_buckets_offset{0};
  std::size_t gnu_chains_offset{0};
  std::size_t sysv_hash_offset{0};
  std::size_t sysv_buckets_offset{0};
  std::size_t sysv_chains_offset{0};
  std::size_t dynamic_offset{0};

  std::size_t symbol_offset(std::size_t index) const {
    return dynsym_offset + index * 24U;
  }

  std::size_t find_symbol(const std::string& name) const {
    for (std::size_t index = 0; index < names.size(); ++index) {
      if (names[index] == name) {
        return index;
      }
    }
    return names.size();
  }

  void set_binding(const std::string& name, std::uint8_t binding) {
    const std::size_t index = find_symbol(name);
    if (index >= names.size()) {
      return;
    }
    std::uint8_t value = 0;
    const std::size_t info_offset = symbol_offset(index) + 4U;
    value = bytes[info_offset];
    value = static_cast<std::uint8_t>(
        (static_cast<std::uint32_t>(binding) << 4U) |
        (static_cast<std::uint32_t>(value) & 0x0fU));
    put_u8(bytes, info_offset, value);
  }

  void zero_bloom_filter() {
    put_u64(bytes, gnu_bloom_offset, 0);
  }

  std::size_t nonzero_gnu_bucket_count() const {
    std::size_t count = 0;
    for (std::uint32_t bucket = 0; bucket < kGnuBucketCount; ++bucket) {
      if (get_u32(bytes, gnu_buckets_offset +
                             static_cast<std::size_t>(bucket) * 4U) != 0) {
        ++count;
      }
    }
    return count;
  }

  void swap_two_gnu_buckets() {
    std::vector<std::uint32_t> positions;
    for (std::uint32_t bucket = 0; bucket < kGnuBucketCount; ++bucket) {
      const std::size_t offset =
          gnu_buckets_offset + static_cast<std::size_t>(bucket) * 4U;
      if (get_u32(bytes, offset) != 0) {
        positions.push_back(bucket);
      }
    }
    if (positions.size() < 2U) {
      return;
    }
    const std::size_t first =
        gnu_buckets_offset + static_cast<std::size_t>(positions[0]) * 4U;
    const std::size_t second =
        gnu_buckets_offset + static_cast<std::size_t>(positions[1]) * 4U;
    const std::uint32_t first_value = get_u32(bytes, first);
    const std::uint32_t second_value = get_u32(bytes, second);
    put_u32(bytes, first, second_value);
    put_u32(bytes, second, first_value);
  }

  void clear_last_gnu_terminator() {
    const std::size_t relative =
        static_cast<std::size_t>(nsyms - 1U - symoffset);
    const std::size_t offset = gnu_chains_offset + relative * 4U;
    put_u32(bytes, offset, get_u32(bytes, offset) & ~1U);
  }

  void tamper_gnu_chain_hash(const std::string& name) {
    const std::size_t index = find_symbol(name);
    if (index < symoffset || index >= names.size()) {
      return;
    }
    const std::size_t relative = index - symoffset;
    const std::size_t offset = gnu_chains_offset + relative * 4U;
    put_u32(bytes, offset, get_u32(bytes, offset) ^ 2U);
  }

  void inject_sysv_self_loop() {
    const std::size_t index = 1U;
    const std::uint32_t bucket =
        djb_hash(names[index]) % kSysvBucketCount;
    put_u32(bytes,
            sysv_buckets_offset + static_cast<std::size_t>(bucket) * 4U,
            static_cast<std::uint32_t>(index));
    put_u32(bytes, sysv_chains_offset + index * 4U,
            static_cast<std::uint32_t>(index));
  }

  void rebuild_sysv_without(const std::string& excluded) {
    const std::size_t bucket_bytes =
        static_cast<std::size_t>(kSysvBucketCount) * 4U;
    const std::size_t chain_bytes = static_cast<std::size_t>(nsyms) * 4U;
    std::fill(bytes.begin() + static_cast<std::ptrdiff_t>(sysv_buckets_offset),
              bytes.begin() + static_cast<std::ptrdiff_t>(
                                  sysv_buckets_offset + bucket_bytes),
              0);
    std::fill(bytes.begin() + static_cast<std::ptrdiff_t>(sysv_chains_offset),
              bytes.begin() + static_cast<std::ptrdiff_t>(
                                  sysv_chains_offset + chain_bytes),
              0);

    std::vector<std::uint32_t> buckets(kSysvBucketCount, 0);
    std::vector<std::uint32_t> chains(nsyms, 0);
    for (std::size_t index = 1; index < names.size(); ++index) {
      if (names[index].empty() || names[index] == excluded) {
        continue;
      }
      const std::uint32_t bucket =
          djb_hash(names[index]) % kSysvBucketCount;
      if (buckets[bucket] == 0) {
        buckets[bucket] = static_cast<std::uint32_t>(index);
        continue;
      }
      std::uint32_t cursor = buckets[bucket];
      while (chains[cursor] != 0) {
        cursor = chains[cursor];
      }
      chains[cursor] = static_cast<std::uint32_t>(index);
    }
    for (std::size_t bucket = 0; bucket < buckets.size(); ++bucket) {
      put_u32(bytes,
              sysv_buckets_offset + static_cast<std::size_t>(bucket) * 4U,
              buckets[bucket]);
    }
    for (std::size_t index = 0; index < chains.size(); ++index) {
      put_u32(bytes, sysv_chains_offset + index * 4U, chains[index]);
    }
  }

  void set_name_out_of_range(const std::string& name) {
    const std::size_t index = find_symbol(name);
    if (index < names.size()) {
      put_u32(bytes, symbol_offset(index),
              static_cast<std::uint32_t>(dynstr_size));
    }
  }

  void make_name_unterminated(const std::string& name) {
    const std::size_t index = find_symbol(name);
    if (index >= names.size() || dynstr_size == 0) {
      return;
    }
    put_u8(bytes, dynstr_offset + dynstr_size - 1U,
           static_cast<std::uint8_t>('X'));
    put_u32(bytes, symbol_offset(index),
            static_cast<std::uint32_t>(dynstr_size - 1U));
  }

  void make_load_segment_writable() {
    put_u32(bytes, 64U + 4U, 6U);
  }

  void remove_sysv_hash_tag() {
    put_u64(bytes, dynamic_offset + 4U * 16U, 0x60000000ULL);
  }

  void make_second_load_overlap() {
    const std::size_t second_header = 64U + 56U;
    put_u32(bytes, second_header, kPtLoad);
    put_u32(bytes, second_header + 4U, 4U);
    put_u64(bytes, second_header + 8U, 0U);
    put_u64(bytes, second_header + 16U, kBaseAddress);
    put_u64(bytes, second_header + 24U, kBaseAddress);
    put_u64(bytes, second_header + 32U,
            static_cast<std::uint64_t>(bytes.size()));
    put_u64(bytes, second_header + 40U,
            static_cast<std::uint64_t>(bytes.size()));
    put_u64(bytes, second_header + 48U, 0x1000U);
  }
};

void write_symbol(std::vector<std::uint8_t>& bytes, std::size_t offset,
                  std::uint32_t name, const SymbolSpec& spec,
                  std::uint64_t value) {
  put_u32(bytes, offset, name);
  put_u8(bytes, offset + 4U,
         static_cast<std::uint8_t>((spec.binding << 4U) | spec.type));
  put_u8(bytes, offset + 5U, spec.other);
  put_u16(bytes, offset + 6U, spec.shndx);
  put_u64(bytes, offset + 8U, value);
  put_u64(bytes, offset + 16U, 4U);
}

Image build_image() {
  Image image;
  std::vector<SymbolSpec> input = {
      {"", 0, 0, 0, 0},
      {"local_only", 0, 2, 0, 1},
      {"alpha", 1, 2, 0, 1},
      {"beta", 1, 2, 0, 1},
      {"gamma", 1, 2, 0, 1},
      {"delta", 1, 2, 0, 1},
      {"epsilon", 1, 2, 0, 1},
      {"zeta", 2, 1, 0, 1},
      {"eta", 1, 2, 0, 1},
      {"theta", 1, 2, 0, 1},
  };
  image.symoffset = 2U;

  std::vector<SymbolSpec> ordered;
  ordered.reserve(input.size());
  for (std::size_t index = 0; index < image.symoffset; ++index) {
    ordered.push_back(input[index]);
  }
  std::vector<SymbolSpec> tail(input.begin() +
                                   static_cast<std::ptrdiff_t>(image.symoffset),
                               input.end());
  std::stable_sort(
      tail.begin(), tail.end(),
      [](const SymbolSpec& left, const SymbolSpec& right) {
        return djb_hash(left.name) % kGnuBucketCount <
               djb_hash(right.name) % kGnuBucketCount;
      });
  ordered.insert(ordered.end(), tail.begin(), tail.end());
  image.nsyms = static_cast<std::uint32_t>(ordered.size());
  image.names.reserve(ordered.size());
  for (const SymbolSpec& spec : ordered) {
    image.names.push_back(spec.name);
  }

  std::vector<std::uint32_t> name_offsets(image.nsyms, 0);
  std::vector<std::uint8_t> dynstr;
  dynstr.push_back(0);
  for (std::size_t index = 1; index < ordered.size(); ++index) {
    name_offsets[index] = static_cast<std::uint32_t>(dynstr.size());
    for (const char character : ordered[index].name) {
      dynstr.push_back(static_cast<std::uint8_t>(character));
    }
    dynstr.push_back(0);
  }
  image.dynstr_size = dynstr.size();

  const std::size_t gnu_size =
      16U + 8U +
      static_cast<std::size_t>(kGnuBucketCount) * 4U +
      static_cast<std::size_t>(image.nsyms - image.symoffset) * 4U;
  const std::size_t sysv_size =
      8U + static_cast<std::size_t>(kSysvBucketCount) * 4U +
      static_cast<std::size_t>(image.nsyms) * 4U;
  const std::size_t dynamic_entries = 8U;
  const std::size_t dynamic_size = dynamic_entries * 16U;

  std::size_t cursor = 0x200U;
  image.dynsym_offset = cursor;
  cursor += static_cast<std::size_t>(image.nsyms) * 24U;
  cursor = align_up(cursor, 8U);
  image.dynstr_offset = cursor;
  cursor += dynstr.size();
  cursor = align_up(cursor, 2U);
  image.versym_offset = cursor;
  cursor += static_cast<std::size_t>(image.nsyms) * 2U;
  cursor = align_up(cursor, 8U);
  image.gnu_hash_offset = cursor;
  cursor += gnu_size;
  cursor = align_up(cursor, 8U);
  image.sysv_hash_offset = cursor;
  cursor += sysv_size;
  cursor = align_up(cursor, 8U);
  const std::size_t dynamic_offset = cursor;
  image.dynamic_offset = dynamic_offset;
  cursor += dynamic_size;
  const std::size_t file_size = align_up(cursor, 16U);
  image.bytes.assign(file_size, 0);

  image.bytes[0] = 0x7fU;
  image.bytes[1] = static_cast<std::uint8_t>('E');
  image.bytes[2] = static_cast<std::uint8_t>('L');
  image.bytes[3] = static_cast<std::uint8_t>('F');
  image.bytes[4] = 2U;
  image.bytes[5] = 1U;
  image.bytes[6] = 1U;
  put_u16(image.bytes, 16U, 3U);
  put_u16(image.bytes, 18U, 62U);
  put_u32(image.bytes, 20U, 1U);
  put_u64(image.bytes, 32U, 64U);
  put_u64(image.bytes, 40U, 0U);
  put_u16(image.bytes, 52U, 64U);
  put_u16(image.bytes, 54U, 56U);
  put_u16(image.bytes, 56U, 2U);
  put_u16(image.bytes, 58U, 64U);
  put_u16(image.bytes, 60U, 0U);
  put_u16(image.bytes, 62U, 0U);

  const std::size_t load_header = 64U;
  put_u32(image.bytes, load_header, kPtLoad);
  put_u32(image.bytes, load_header + 4U, 4U);
  put_u64(image.bytes, load_header + 8U, 0U);
  put_u64(image.bytes, load_header + 16U, kBaseAddress);
  put_u64(image.bytes, load_header + 24U, kBaseAddress);
  put_u64(image.bytes, load_header + 32U,
          static_cast<std::uint64_t>(file_size));
  put_u64(image.bytes, load_header + 40U,
          static_cast<std::uint64_t>(file_size));
  put_u64(image.bytes, load_header + 48U, 0x1000U);

  const std::size_t dynamic_header = load_header + 56U;
  put_u32(image.bytes, dynamic_header, kPtDynamic);
  put_u32(image.bytes, dynamic_header + 4U, 4U);
  put_u64(image.bytes, dynamic_header + 8U,
          static_cast<std::uint64_t>(dynamic_offset));
  put_u64(image.bytes, dynamic_header + 16U,
          kBaseAddress + static_cast<std::uint64_t>(dynamic_offset));
  put_u64(image.bytes, dynamic_header + 24U,
          kBaseAddress + static_cast<std::uint64_t>(dynamic_offset));
  put_u64(image.bytes, dynamic_header + 32U,
          static_cast<std::uint64_t>(dynamic_size));
  put_u64(image.bytes, dynamic_header + 40U,
          static_cast<std::uint64_t>(dynamic_size));
  put_u64(image.bytes, dynamic_header + 48U, 8U);

  for (std::size_t index = 0; index < ordered.size(); ++index) {
    const std::uint64_t value =
        ordered[index].shndx == 0 ? 0U : 0x1000U + index;
    write_symbol(image.bytes, image.symbol_offset(index), name_offsets[index],
                 ordered[index], value);
  }
  for (std::size_t index = 0; index < dynstr.size(); ++index) {
    image.bytes[image.dynstr_offset + index] = dynstr[index];
  }

  const std::size_t gnu_bloom = image.gnu_hash_offset + 16U;
  image.gnu_bloom_offset = gnu_bloom;
  image.gnu_buckets_offset = gnu_bloom + 8U;
  image.gnu_chains_offset =
      image.gnu_buckets_offset +
      static_cast<std::size_t>(kGnuBucketCount) * 4U;
  put_u32(image.bytes, image.gnu_hash_offset, kGnuBucketCount);
  put_u32(image.bytes, image.gnu_hash_offset + 4U, image.symoffset);
  put_u32(image.bytes, image.gnu_hash_offset + 8U, 1U);
  put_u32(image.bytes, image.gnu_hash_offset + 12U, 5U);

  std::uint64_t bloom = 0;
  std::vector<std::uint32_t> gnu_buckets(kGnuBucketCount, 0);
  std::vector<std::uint32_t> gnu_chains(
      static_cast<std::size_t>(image.nsyms - image.symoffset), 0);
  for (std::uint32_t bucket = 0; bucket < kGnuBucketCount; ++bucket) {
    std::uint32_t previous = 0;
    bool has_previous = false;
    for (std::size_t index = image.symoffset;
         index < static_cast<std::size_t>(image.nsyms); ++index) {
      const std::uint32_t hash = djb_hash(image.names[index]);
      bloom |= std::uint64_t{1}
               << static_cast<unsigned int>(hash % 64U);
      bloom |= std::uint64_t{1}
               << static_cast<unsigned int>((hash >> 5U) % 64U);
      if (hash % kGnuBucketCount != bucket) {
        continue;
      }
      if (gnu_buckets[bucket] == 0) {
        gnu_buckets[bucket] = static_cast<std::uint32_t>(index);
      }
      if (has_previous) {
        gnu_chains[static_cast<std::size_t>(previous) - image.symoffset] =
            djb_hash(image.names[previous]) & ~1U;
      }
      previous = static_cast<std::uint32_t>(index);
      has_previous = true;
    }
    if (has_previous) {
      gnu_chains[static_cast<std::size_t>(previous) - image.symoffset] =
          djb_hash(image.names[previous]) | 1U;
    }
  }
  put_u64(image.bytes, image.gnu_bloom_offset, bloom);
  for (std::size_t bucket = 0; bucket < gnu_buckets.size(); ++bucket) {
    put_u32(image.bytes,
            image.gnu_buckets_offset + bucket * 4U,
            gnu_buckets[bucket]);
  }
  for (std::size_t index = 0; index < gnu_chains.size(); ++index) {
    put_u32(image.bytes, image.gnu_chains_offset + index * 4U,
            gnu_chains[index]);
  }

  image.sysv_buckets_offset = image.sysv_hash_offset + 8U;
  image.sysv_chains_offset =
      image.sysv_buckets_offset +
      static_cast<std::size_t>(kSysvBucketCount) * 4U;
  put_u32(image.bytes, image.sysv_hash_offset, kSysvBucketCount);
  put_u32(image.bytes, image.sysv_hash_offset + 4U, image.nsyms);
  image.rebuild_sysv_without(std::string{});

  const std::size_t dynamic_offsets[8] = {
      6U, 11U, 5U, 10U, 4U, 0x6ffffef5U, 0x6ffffff0U, 0U};
  for (std::size_t index = 0; index < dynamic_entries; ++index) {
    const std::size_t entry = dynamic_offset + index * 16U;
    put_u64(image.bytes, entry, dynamic_offsets[index]);
    std::uint64_t payload = 0;
    if (dynamic_offsets[index] == 6U) {
      payload = kBaseAddress + static_cast<std::uint64_t>(image.dynsym_offset);
    } else if (dynamic_offsets[index] == 11U) {
      payload = 24U;
    } else if (dynamic_offsets[index] == 5U) {
      payload = kBaseAddress + static_cast<std::uint64_t>(image.dynstr_offset);
    } else if (dynamic_offsets[index] == 10U) {
      payload = static_cast<std::uint64_t>(image.dynstr_size);
    } else if (dynamic_offsets[index] == 4U) {
      payload = kBaseAddress + static_cast<std::uint64_t>(image.sysv_hash_offset);
    } else if (dynamic_offsets[index] == 0x6ffffef5U) {
      payload = kBaseAddress + static_cast<std::uint64_t>(image.gnu_hash_offset);
    } else if (dynamic_offsets[index] == 0x6ffffff0U) {
      payload = kBaseAddress + static_cast<std::uint64_t>(image.versym_offset);
    }
    put_u64(image.bytes, entry + 8U, payload);
  }
  return image;
}

void print_report(const elf_audit::AuditReport& report) {
  for (const elf_audit::Diagnostic& diagnostic : report.diagnostics) {
    std::cerr << "  " << elf_audit::error_code_name(diagnostic.code)
              << " at 0x" << std::hex << diagnostic.offset << std::dec
              << ": " << diagnostic.message << '\n';
  }
}

void expect_error(const Image& image, elf_audit::ErrorCode expected,
                  const std::string& label) {
  const elf_audit::AuditReport report = elf_audit::audit_elf64(image.bytes);
  const bool matched = report.has_error(expected);
  check(!report.ok && matched,
        label + " should fail with " +
            elf_audit::error_code_name(expected));
  if (report.ok || !matched) {
    print_report(report);
  }
}

void test_valid_double_hash_image() {
  const Image image = build_image();
  const elf_audit::AuditReport report = elf_audit::audit_elf64(image.bytes);
  check(report.ok, "valid ELF64 image with GNU and SysV hashes must pass");
  if (!report.ok) {
    print_report(report);
  }
  check(report.symbol_count == image.nsyms,
        "valid image reports the complete dynamic symbol count");
  check(report.gnu_symoffset == image.symoffset,
        "valid image reports DT_GNU_HASH symoffset");
  check(report.gnu_bucket_count == kGnuBucketCount,
        "valid image reports GNU bucket count");
  check(report.sysv_bucket_count == kSysvBucketCount,
        "valid image reports SysV bucket count");
  check(report.has_sysv_hash, "valid image reports DT_HASH");
  check(report.has_versym, "valid image reports DT_VERSYM");
  check(!report.symbol_count_inferred,
        "DT_HASH provides an authoritative symbol count");
  check(report.gnu_lookup_exports == report.sysv_lookup_exports,
        "GNU and SysV export views are identical");
  check(report.gnu_lookup_exports.size() == 8U,
        "all eight defined globals are visible in both hash views");
}

void test_bloom_bit_erasure() {
  Image image = build_image();
  image.zero_bloom_filter();
  expect_error(image, elf_audit::ErrorCode::kBloomMismatch,
               "zeroed Bloom filter");
}

void test_gnu_bucket_disorder() {
  Image image = build_image();
  check(image.nonzero_gnu_bucket_count() >= 2U,
        "fixture exercises at least two GNU buckets");
  image.swap_two_gnu_buckets();
  expect_error(image, elf_audit::ErrorCode::kBadGnuBucketOrder,
               "out-of-order GNU buckets");
}

void test_gnu_missing_terminator() {
  Image image = build_image();
  image.clear_last_gnu_terminator();
  expect_error(image, elf_audit::ErrorCode::kBadGnuChain,
               "GNU chain without a low-bit terminator");
}

void test_gnu_chain_hash_mismatch() {
  Image image = build_image();
  image.tamper_gnu_chain_hash("alpha");
  expect_error(image, elf_audit::ErrorCode::kGnuHashMismatch,
               "GNU chain hash mismatch for a symbol");
}

void test_sysv_chain_loop() {
  Image image = build_image();
  image.inject_sysv_self_loop();
  expect_error(image, elf_audit::ErrorCode::kSysvChainCycle,
               "looping SysV chain");
}

void test_hash_view_mismatch() {
  Image image = build_image();
  image.rebuild_sysv_without("alpha");
  expect_error(image, elf_audit::ErrorCode::kHashViewMismatch,
               "GNU/SysV ghost export view mismatch");
}

void test_st_name_out_of_range() {
  Image image = build_image();
  image.set_name_out_of_range("alpha");
  expect_error(image, elf_audit::ErrorCode::kStringOutOfBounds,
               "st_name outside DT_STRSZ");
}

void test_st_name_without_nul() {
  Image image = build_image();
  image.make_name_unterminated("alpha");
  expect_error(image, elf_audit::ErrorCode::kStringNotTerminated,
               "st_name without a NUL terminator");
}

void test_hidden_global_before_symoffset() {
  Image image = build_image();
  image.set_binding("local_only", 1U);
  expect_error(image, elf_audit::ErrorCode::kHiddenExportBeforeSymoffset,
               "defined global hidden below symoffset");
}

void test_tables_must_be_read_only() {
  Image image = build_image();
  image.make_load_segment_writable();
  expect_error(image, elf_audit::ErrorCode::kTableNotReadOnly,
               "dynamic hash tables in a writable PT_LOAD");
}

void test_symbol_count_authority_policy() {
  Image image = build_image();
  image.remove_sysv_hash_tag();

  const elf_audit::AuditReport strict_report =
      elf_audit::audit_elf64(image.bytes);
  check(!strict_report.ok &&
            strict_report.has_error(
                elf_audit::ErrorCode::kSymbolCountUnavailable),
        "GNU-only image without SHT_DYNSYM fails closed by default");

  elf_audit::AuditOptions options;
  options.require_authoritative_symbol_count = false;
  const elf_audit::AuditReport inferred_report =
      elf_audit::audit_elf64(image.bytes, options);
  check(inferred_report.ok && inferred_report.symbol_count_inferred,
        "explicit inference mode accepts a GNU-chain-derived symbol count");
  check(inferred_report.symbol_count == image.nsyms,
        "inference mode derives the complete fixture symbol count");
}

void test_overlapping_load_segments() {
  Image image = build_image();
  image.make_second_load_overlap();
  expect_error(image, elf_audit::ErrorCode::kLoadSegmentOverlap,
               "overlapping PT_LOAD segments");
}

void test_truncations_fail_safely() {
  const Image image = build_image();
  bool all_rejected = true;
  for (std::size_t size = 0; size < image.bytes.size(); ++size) {
    const elf_audit::AuditReport report =
        elf_audit::audit_elf64(image.bytes.data(), size);
    if (report.ok) {
      all_rejected = false;
      break;
    }
  }
  check(all_rejected, "every truncated image is rejected");
  const elf_audit::AuditReport null_report = elf_audit::audit_elf64(nullptr, 0);
  check(!null_report.ok && null_report.has_error(
                               elf_audit::ErrorCode::kFileTooSmall),
        "empty/null input fails safely");
}

}  // namespace

int main() {
  test_valid_double_hash_image();
  test_bloom_bit_erasure();
  test_gnu_bucket_disorder();
  test_gnu_missing_terminator();
  test_gnu_chain_hash_mismatch();
  test_sysv_chain_loop();
  test_hash_view_mismatch();
  test_st_name_out_of_range();
  test_st_name_without_nul();
  test_hidden_global_before_symoffset();
  test_tables_must_be_read_only();
  test_symbol_count_authority_policy();
  test_overlapping_load_segments();
  test_truncations_fail_safely();

  if (g_failures != 0) {
    std::cerr << g_failures << " of " << g_checks << " checks failed\n";
    return 1;
  }
  std::cout << "all " << g_checks << " checks passed\n";
  return 0;
}
