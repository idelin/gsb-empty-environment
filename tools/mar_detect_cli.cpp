#include "mar_detector/mar_detector.hpp"

#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: mar_detect_cli <archive.mar>\n";
    return 2;
  }

  std::ifstream input(argv[1], std::ios::binary);
  if (!input) {
    std::cerr << "error: cannot open archive: " << argv[1] << '\n';
    return 2;
  }

  const std::istreambuf_iterator<char> begin(input);
  const std::istreambuf_iterator<char> end;
  const std::vector<std::uint8_t> bytes(begin, end);
  if (input.bad()) {
    std::cerr << "error: failed reading archive: " << argv[1] << '\n';
    return 2;
  }

  mar_detector::DetectionOptions options;
  options.verify_signatures = false;
  const mar_detector::DetectionReport report =
      mar_detector::detectMar(bytes, options);

  std::cout << report.toJson() << '\n';
  return report.hasCriticalFinding() ? 1 : 0;
}
