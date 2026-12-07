#include "ods_scan.hpp"

#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace {

std::string escape_json(const std::string &value) {
  std::string out;
  out.reserve(value.size());
  for (char c : value) {
    switch (c) {
    case '\\':
      out += "\\\\";
      break;
    case '"':
      out += "\\\"";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      out += c;
      break;
    }
  }
  return out;
}

} // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::cerr << "usage: ods_scan_cli <raw-disk-image>\n";
    return 2;
  }

  std::ifstream input(argv[1], std::ios::binary);
  if (!input) {
    std::cerr << "cannot open image: " << argv[1] << '\n';
    return 1;
  }
  std::vector<std::uint8_t> image((std::istreambuf_iterator<char>(input)),
                                  std::istreambuf_iterator<char>());

  const ods_scan::ScanReport report =
      ods_scan::scan_volume(image.data(), image.size());

  std::cout << "{\n";
  std::cout << "  \"volume_identified\": "
            << (report.volume_identified ? "true" : "false") << ",\n";
  std::cout << "  \"image_size\": " << report.image_size << ",\n";
  std::cout << "  \"total_sectors\": " << report.total_sectors << ",\n";
  std::cout << "  \"home\": {"
            << "\"lbn\":" << report.home.lbn << ",\"checksum1_ok\":"
            << (report.home.checksum1_ok ? "true" : "false")
            << ",\"checksum2_ok\":"
            << (report.home.checksum2_ok ? "true" : "false")
            << ",\"structure_level\":"
            << static_cast<unsigned>(report.home.structure_level)
            << ",\"cluster_factor\":" << report.home.cluster_factor
            << ",\"max_files\":" << report.home.max_files
            << ",\"index_bitmap_lbn\":" << report.home.index_bitmap_lbn
            << ",\"index_bitmap_blocks\":" << report.home.index_bitmap_blocks
            << ",\"first_file_header_lbn\":"
            << report.home.first_file_header_lbn << "},\n";

  std::cout << "  \"files\": [";
  for (std::size_t i = 0; i < report.files.size(); ++i) {
    if (i != 0) {
      std::cout << ',';
    }
    const ods_scan::FileInfo &file = report.files[i];
    std::cout << "{\"file_number\":" << file.file_number
              << ",\"sequence\":" << file.sequence
              << ",\"header_lbn\":" << file.header_lbn
              << ",\"directory\":" << (file.directory ? "true" : "false")
              << ",\"extents\":[";
    for (std::size_t j = 0; j < file.extents.size(); ++j) {
      if (j != 0) {
        std::cout << ',';
      }
      const ods_scan::Extent &extent = file.extents[j];
      std::cout << "{\"vbn\":" << extent.vbn << ",\"lbn\":" << extent.lbn
                << ",\"blocks\":" << extent.blocks
                << ",\"format\":" << static_cast<unsigned>(extent.format)
                << ",\"segment\":" << extent.segment << '}';
    }
    std::cout << "]}";
  }
  std::cout << "],\n";

  std::cout << "  \"findings\": [";
  for (std::size_t i = 0; i < report.findings.size(); ++i) {
    if (i != 0) {
      std::cout << ',';
    }
    const ods_scan::Finding &finding = report.findings[i];
    std::cout << "{\"code\":\"" << ods_scan::to_string(finding.code)
              << "\",\"severity\":\"" << ods_scan::to_string(finding.severity)
              << "\",\"message\":\"" << escape_json(finding.message)
              << "\",\"byte_offset\":" << finding.byte_offset
              << ",\"lbn\":" << finding.lbn
              << ",\"file_number\":" << finding.file_number
              << ",\"segment\":" << finding.segment << '}';
  }
  std::cout << "]\n}\n";
  return report.has_errors() ? 1 : 0;
}
