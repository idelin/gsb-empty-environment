#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

void put_u16(std::uint8_t* p, std::uint16_t value) {
  p[0] = static_cast<std::uint8_t>(value & 0xFFU);
  p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
}

void put_u32(std::uint8_t* p, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    p[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU);
  }
}

void put_u64(std::uint8_t* p, std::uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    p[i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU);
  }
}

void put_f64(std::uint8_t* p, double value) {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  put_u64(p, bits);
}

void fixed_text(std::uint8_t* p, std::size_t size, const std::string& text) {
  std::memset(p, 0, size);
  std::memcpy(p, text.data(), std::min(size, text.size()));
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::cerr << "usage: las_generate <output.las> <point_count> [extra_bytes]\n";
    return 1;
  }
  const std::string path = argv[1];
  const std::uint64_t point_count = std::stoull(argv[2]);
  const std::uint16_t extra_bytes = argc > 3
      ? static_cast<std::uint16_t>(std::stoul(argv[3]))
      : 16U;
  const std::uint16_t record_length =
      static_cast<std::uint16_t>(30U + extra_bytes);

  std::FILE* output = std::fopen(path.c_str(), "wb");
  if (output == nullptr) {
    std::perror("fopen");
    return 2;
  }

  std::vector<std::uint8_t> header(375, 0);
  std::memcpy(header.data(), "LASF", 4);
  header[24] = 1;
  header[25] = 4;
  fixed_text(header.data() + 26, 32, "las14-stream-generator");
  fixed_text(header.data() + 58, 32, "las14-tools");
  put_u16(header.data() + 90, 350);
  put_u16(header.data() + 92, 2026);
  put_u16(header.data() + 94, 375);
  put_u32(header.data() + 100, 1);
  header[104] = 6;
  put_u16(header.data() + 105, record_length);
  put_u32(header.data() + 107,
          point_count <= UINT32_MAX ? static_cast<std::uint32_t>(point_count) : 0);
  put_f64(header.data() + 131, 0.001);
  put_f64(header.data() + 139, 0.001);
  put_f64(header.data() + 147, 0.001);
  put_f64(header.data() + 155, 500000.0);
  put_f64(header.data() + 163, 400000.0);
  put_f64(header.data() + 171, 100.0);
  put_f64(header.data() + 179, 500025.0);
  put_f64(header.data() + 187, 500025.0);
  put_f64(header.data() + 195, 400012.0);
  put_f64(header.data() + 203, 400012.0);
  put_f64(header.data() + 211, 102.0);
  put_f64(header.data() + 219, 102.0);
  const std::uint64_t point_offset = 375 + 54;
  const std::uint64_t point_end =
      point_offset + point_count * static_cast<std::uint64_t>(record_length);
  put_u32(header.data() + 96, static_cast<std::uint32_t>(point_offset));
  put_u64(header.data() + 235, point_end);
  put_u32(header.data() + 243, 1);
  put_u64(header.data() + 247, point_count);
  put_u64(header.data() + 255, point_count);
  if (point_count <= UINT32_MAX) {
    put_u32(header.data() + 111, static_cast<std::uint32_t>(point_count));
  }

  std::vector<std::uint8_t> vlr(54, 0);
  fixed_text(vlr.data() + 2, 16, "LAS14_GEN");
  put_u16(vlr.data() + 18, 1);
  put_u16(vlr.data() + 20, 0);
  fixed_text(vlr.data() + 22, 32, "empty generator VLR");

  std::vector<std::uint8_t> evlr(60, 0);
  fixed_text(evlr.data() + 2, 16, "LAS14_GEN_E");
  put_u16(evlr.data() + 18, 2);
  put_u64(evlr.data() + 20, 0);
  fixed_text(evlr.data() + 28, 32, "empty generator EVLR");

  std::vector<std::uint8_t> record(record_length, 0);
  put_u32(record.data() + 0, 25000U);
  put_u32(record.data() + 4, 12000U);
  put_u32(record.data() + 8, 2000U);
  put_u16(record.data() + 12, 12345);
  record[14] = 0x11;
  record[15] = 0x00;
  record[16] = 2;
  put_u16(record.data() + 17, 1000);
  record[19] = 7;
  put_u16(record.data() + 20, 65535);
  put_f64(record.data() + 22, 100000.25);
  for (std::uint16_t offset = 30; offset < record_length; ++offset) {
    record[offset] = static_cast<std::uint8_t>(offset * 17U);
  }

  if (std::fwrite(header.data(), 1, header.size(), output) != header.size() ||
      std::fwrite(vlr.data(), 1, vlr.size(), output) != vlr.size()) {
    std::perror("fwrite header");
    std::fclose(output);
    return 3;
  }

  constexpr std::size_t kBatchSize = 1U << 20;
  std::vector<std::uint8_t> batch(kBatchSize);
  std::size_t used = 0;
  for (std::uint64_t index = 0; index < point_count; ++index) {
    if (used + record_length > batch.size()) {
      if (std::fwrite(batch.data(), 1, used, output) != used) {
        std::perror("fwrite points");
        std::fclose(output);
        return 3;
      }
      used = 0;
    }
    std::memcpy(batch.data() + used, record.data(), record_length);
    used += record_length;
  }
  if (used != 0 && std::fwrite(batch.data(), 1, used, output) != used) {
    std::perror("fwrite points tail");
    std::fclose(output);
    return 3;
  }
  if (std::fwrite(evlr.data(), 1, evlr.size(), output) != evlr.size()) {
    std::perror("fwrite evlr");
    std::fclose(output);
    return 3;
  }
  if (std::fclose(output) != 0) {
    std::perror("fclose");
    return 3;
  }

  const double gib = static_cast<double>(
      375 + 54 + point_count * record_length + 60) /
      (1024.0 * 1024.0 * 1024.0);
  std::cout << "wrote " << path << " points=" << point_count
            << " record_bytes=" << record_length
            << " approximate_gib=" << gib << '\n';
  return 0;
}
