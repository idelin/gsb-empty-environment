#include "ods_scan.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint32_t kBlock = 512;

void put16(Bytes &data, std::size_t offset, std::uint16_t value) {
  data[offset] = static_cast<std::uint8_t>(value & 0xFF);
  data[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
}

void put32(Bytes &data, std::size_t offset, std::uint32_t value) {
  for (std::size_t i = 0; i < 4; ++i) {
    data[offset + i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFF);
  }
}

std::uint16_t get16(const Bytes &data, std::size_t offset) {
  return static_cast<std::uint16_t>(data[offset]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[offset + 1])
                                    << 8);
}

std::uint16_t sum_words(const Bytes &data, std::size_t offset,
                        std::size_t words) {
  std::uint32_t sum = 0;
  for (std::size_t i = 0; i < words; ++i) {
    sum += get16(data, offset + i * 2);
    sum &= 0xFFFF;
  }
  return static_cast<std::uint16_t>(sum);
}

std::uint16_t fmt0(std::uint32_t lbn) {
  return static_cast<std::uint16_t>(lbn & 0x3FFF);
}

std::uint16_t fmt1_count(std::uint32_t count, std::uint32_t lbn,
                         std::uint16_t &low) {
  low = static_cast<std::uint16_t>(lbn & 0xFFFF);
  return static_cast<std::uint16_t>(0x4000u | ((count & 0xFFu) << 0) |
                                    (((lbn >> 16) & 0x3Fu) << 8));
}

std::uint16_t fmt2_count(std::uint32_t count) {
  return static_cast<std::uint16_t>(0x8000u | (count & 0x3FFFu));
}

class Image {
public:
  explicit Image(std::uint32_t total_sectors = 128, std::uint32_t max_files = 8)
      : total_sectors_(total_sectors), max_files_(max_files) {
    data_.assign(total_sectors_ * kBlock, 0);
    build_home();
  }

  Bytes &data() { return data_; }
  const Bytes &data() const { return data_; }
  std::uint32_t total_sectors() const { return total_sectors_; }

  void write_home() { build_home(); }

  void set_index_bit(std::uint32_t file_number) {
    auto &block = data_[2 * kBlock + (file_number - 1) / 8];
    block |= static_cast<std::uint8_t>(1u << ((file_number - 1) & 7u));
  }

  void write_header(std::uint32_t file_number, std::uint16_t segment,
                    std::uint32_t filechar, std::uint16_t extension_file,
                    const std::vector<std::uint16_t> &map_words) {
    const std::size_t base =
        static_cast<std::size_t>(3 + file_number - 1) * kBlock;
    std::fill(data_.begin() + static_cast<std::ptrdiff_t>(base),
              data_.begin() + static_cast<std::ptrdiff_t>(base + kBlock), 0);

    data_[base + 0] = 40;
    data_[base + 1] = 100;
    data_[base + 2] = 255;
    data_[base + 3] = 255;
    put16(data_, base + 4, segment);
    put16(data_, base + 6, 0x0201);
    put16(data_, base + 8, static_cast<std::uint16_t>(file_number));
    put16(data_, base + 10, 1);
    put16(data_, base + 12, 0);
    put16(data_, base + 14, extension_file);
    put16(data_, base + 16, 0);
    put16(data_, base + 18, 0);
    put32(data_, base + 52, filechar);
    data_[base + 58] = static_cast<std::uint8_t>(map_words.size() & 0xFF);

    for (std::size_t i = 0; i < map_words.size(); ++i) {
      put16(data_, base + 200 + i * 2, map_words[i]);
    }

    put16(data_, base + 510,
          sum_words(data_, base, ods_scan::kFileHeaderChecksumWord));
  }

  void corrupt_header_checksum(std::uint32_t file_number) {
    const std::size_t base =
        static_cast<std::size_t>(3 + file_number - 1) * kBlock;
    data_[base + 510] ^= 0xFF;
  }

  void set_header_offsets(std::uint32_t file_number, std::uint8_t idoffset,
                          std::uint8_t mpoffset, std::uint8_t acoffset,
                          std::uint8_t rsoffset) {
    const std::size_t base =
        static_cast<std::size_t>(3 + file_number - 1) * kBlock;
    data_[base + 0] = idoffset;
    data_[base + 1] = mpoffset;
    data_[base + 2] = acoffset;
    data_[base + 3] = rsoffset;
    put16(data_, base + 510,
          sum_words(data_, base, ods_scan::kFileHeaderChecksumWord));
  }

  void mark_storage_free(std::uint32_t lbn) {
    data_[11 * kBlock + (lbn / 8)] |=
        static_cast<std::uint8_t>(1u << (lbn & 7u));
  }

private:
  void build_home() {
    const std::size_t base = kBlock;
    std::fill(data_.begin() + static_cast<std::ptrdiff_t>(base),
              data_.begin() + static_cast<std::ptrdiff_t>(base + kBlock), 0);

    put32(data_, base + 0, 1);
    put32(data_, base + 4, 0);
    put32(data_, base + 8, 0);
    data_[base + 12] = 1;
    data_[base + 13] = 2;
    put16(data_, base + 14, 1);
    put16(data_, base + 16, 1);
    put16(data_, base + 22, 1);
    put32(data_, base + 24, 2);
    put32(data_, base + 28, max_files_);
    const std::uint32_t bitmap_blocks = (max_files_ + 4095u) / 4096u;
    put16(data_, base + 32, static_cast<std::uint16_t>(bitmap_blocks));

    put16(data_, base + 58, sum_words(data_, base, 29));
    put16(data_, base + 510, sum_words(data_, base, 255));
  }

  std::uint32_t total_sectors_;
  std::uint32_t max_files_;
  Bytes data_;
};

bool contains(const ods_scan::ScanReport &report, ods_scan::FindingCode code) {
  for (const auto &finding : report.findings) {
    if (finding.code == code) {
      return true;
    }
  }
  return false;
}

void test_fm2_formats_and_truncation() {
  Bytes data(16, 0);

  put16(data, 0, fmt0(5));
  auto decoded = ods_scan::decode_fm2(data.data(), 2, 0);
  assert(decoded.status == ods_scan::Fm2DecodeStatus::ok);
  assert(decoded.pointer.format == 0);
  assert(decoded.pointer.words == 1);
  assert(decoded.pointer.lbn == 5);
  assert(decoded.pointer.block_count == 1);
  decoded = ods_scan::decode_fm2(data.data(), 1, 0);
  assert(decoded.status == ods_scan::Fm2DecodeStatus::truncated);

  std::uint16_t low = 0;
  put16(data, 0, fmt1_count(3, 0x21234, low));
  put16(data, 2, low);
  decoded = ods_scan::decode_fm2(data.data(), 4, 0);
  assert(decoded.status == ods_scan::Fm2DecodeStatus::ok);
  assert(decoded.pointer.format == 1);
  assert(decoded.pointer.lbn == 0x21234);
  assert(decoded.pointer.block_count == 3);
  decoded = ods_scan::decode_fm2(data.data(), 3, 0);
  assert(decoded.status == ods_scan::Fm2DecodeStatus::truncated);

  put16(data, 0, fmt2_count(5));
  put16(data, 2, 0x5678);
  put16(data, 4, 0x0001);
  decoded = ods_scan::decode_fm2(data.data(), 6, 0);
  assert(decoded.status == ods_scan::Fm2DecodeStatus::ok);
  assert(decoded.pointer.format == 2);
  assert(decoded.pointer.lbn == 0x15678);
  assert(decoded.pointer.block_count == 5);
  decoded = ods_scan::decode_fm2(data.data(), 5, 0);
  assert(decoded.status == ods_scan::Fm2DecodeStatus::truncated);

  put16(data, 0, 0xC000);
  put16(data, 2, 7);
  put16(data, 4, 0x9ABC);
  put16(data, 6, 0x0002);
  decoded = ods_scan::decode_fm2(data.data(), 8, 0);
  assert(decoded.status == ods_scan::Fm2DecodeStatus::ok);
  assert(decoded.pointer.format == 3);
  assert(decoded.pointer.lbn == 0x29ABC);
  assert(decoded.pointer.block_count == 7);
  decoded = ods_scan::decode_fm2(data.data(), 7, 0);
  assert(decoded.status == ods_scan::Fm2DecodeStatus::truncated);
}

void test_home_and_header_checksums() {
  Image image;
  image.write_header(2, 0, 0, 0, {fmt2_count(1), 20, 0});
  image.set_index_bit(2);
  auto report = ods_scan::scan_volume(image.data().data(), image.data().size());
  assert(report.home.checksum1_ok);
  assert(report.home.checksum2_ok);
  assert(report.volume_identified);

  image.data()[kBlock + 28] ^= 0xFF;
  image.write_header(2, 0, 0, 0, {fmt2_count(1), 20, 0});
  report = ods_scan::scan_volume(image.data().data(), image.data().size());
  assert(contains(report, ods_scan::FindingCode::home_checksum2_mismatch));

  Image home_image;
  home_image.data()[kBlock + 0] ^= 0xFF;
  report =
      ods_scan::scan_volume(home_image.data().data(), home_image.data().size());
  assert(contains(report, ods_scan::FindingCode::home_checksum1_mismatch));

  Image header_image;
  header_image.write_header(2, 0, 0, 0, {fmt2_count(1), 20, 0});
  header_image.set_index_bit(2);
  header_image.corrupt_header_checksum(2);
  report = ods_scan::scan_volume(header_image.data().data(),
                                 header_image.data().size());
  assert(
      contains(report, ods_scan::FindingCode::file_header_checksum_mismatch));
}

void test_header_offsets_and_map_truncation() {
  Image image;
  image.write_header(2, 0, 0, 0, {fmt2_count(1), 20, 0});
  image.set_index_bit(2);
  image.set_header_offsets(2, 40, 200, 150, 255);

  auto report = ods_scan::scan_volume(image.data().data(), image.data().size());
  assert(contains(report, ods_scan::FindingCode::header_offsets_non_monotonic));

  Image truncated;
  truncated.write_header(2, 0, 0, 0, {0xC000});
  truncated.set_index_bit(2);
  report =
      ods_scan::scan_volume(truncated.data().data(), truncated.data().size());
  assert(contains(report, ods_scan::FindingCode::fm2_truncated));
}

void test_fm2_range_overflow() {
  Image image;
  std::uint16_t low = 0;
  image.write_header(2, 0, 0, 0, {fmt1_count(2, 130, low), low});
  image.set_index_bit(2);

  auto report = ods_scan::scan_volume(image.data().data(), image.data().size());
  assert(contains(report, ods_scan::FindingCode::fm2_lbn_range_overflow));
}

void test_extension_chain_cycle() {
  Image image(128, 4);
  image.write_header(1, 0, 0, 2, {});
  image.write_header(2, 1, 0, 1, {});
  image.set_index_bit(1);

  auto report = ods_scan::scan_volume(image.data().data(), image.data().size());
  assert(contains(report, ods_scan::FindingCode::extension_chain_cycle));
}

void test_lbn_alias_and_free_block() {
  Image image;
  image.write_header(2, 0, 0, 0, {fmt2_count(2), 20, 0});
  image.write_header(3, 0, 0, 0, {fmt2_count(1), 20, 0});
  image.write_header(4, 0, 0, 0, {fmt2_count(2), 10, 0});
  image.set_index_bit(2);
  image.set_index_bit(3);
  image.set_index_bit(4);
  image.mark_storage_free(21);

  auto report = ods_scan::scan_volume(image.data().data(), image.data().size());
  assert(contains(report, ods_scan::FindingCode::lbn_alias));
  assert(contains(report, ods_scan::FindingCode::mapped_lbn_marked_free));
}

void test_directory_cycle_and_alignment() {
  Image image;
  image.write_header(6, 0, 1u << 13, 0, {fmt2_count(1), 30, 0});
  image.set_index_bit(6);

  const std::size_t block = 30 * kBlock;
  put16(image.data(), block + 0, 7);
  image.data()[block + 5] = 0;

  auto report = ods_scan::scan_volume(image.data().data(), image.data().size());
  assert(contains(report, ods_scan::FindingCode::directory_record_unaligned));

  std::fill(image.data().begin() + static_cast<std::ptrdiff_t>(block),
            image.data().begin() + static_cast<std::ptrdiff_t>(block + kBlock),
            0);
  put16(image.data(), block + 0, 14);
  image.data()[block + 5] = 1;
  put16(image.data(), block + 6, 1);
  put16(image.data(), block + 8, 6);

  report = ods_scan::scan_volume(image.data().data(), image.data().size());
  assert(contains(report, ods_scan::FindingCode::directory_cycle));

  std::fill(image.data().begin() + static_cast<std::ptrdiff_t>(block),
            image.data().begin() + static_cast<std::ptrdiff_t>(block + kBlock),
            0);
  put16(image.data(), block + 0, 600);
  report = ods_scan::scan_volume(image.data().data(), image.data().size());
  assert(
      contains(report, ods_scan::FindingCode::directory_record_out_of_bounds));
}

} // namespace

int main() {
  test_fm2_formats_and_truncation();
  test_home_and_header_checksums();
  test_header_offsets_and_map_truncation();
  test_fm2_range_overflow();
  test_extension_chain_cycle();
  test_lbn_alias_and_free_block();
  test_directory_cycle_and_alignment();
  std::cout << "ods_scan_tests: all checks passed\n";
  return 0;
}
