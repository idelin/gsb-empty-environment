#include "emst/emst.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

double now_seconds() {
  using clock = std::chrono::steady_clock;
  return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

std::vector<emst::Point3> read_text_points(const std::string& path) {
  std::istream* input = &std::cin;
  std::ifstream file;
  if (!path.empty() && path != "-") {
    file.open(path);
    if (!file) {
      std::fprintf(stderr, "cannot open input file: %s\n", path.c_str());
      std::exit(2);
    }
    input = &file;
  }

  std::vector<emst::Point3> points;
  std::string line;
  while (std::getline(*input, line)) {
    for (char& character : line) {
      if (character == ',') character = ' ';
    }
    std::istringstream stream(line);
    std::vector<double> values;
    double value = 0.0;
    while (stream >> value) {
      values.push_back(value);
    }
    if (values.size() >= 3) {
      points.push_back({values[0], values[1], values[2]});
    }
  }
  return points;
}

std::vector<emst::Point3> read_binary_points(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    std::fprintf(stderr, "cannot open binary input file: %s\n", path.c_str());
    std::exit(2);
  }
  std::vector<double> values;
  double value = 0.0;
  while (file.read(reinterpret_cast<char*>(&value), sizeof(value))) {
    values.push_back(value);
  }
  if (values.size() % 3 != 0) {
    std::fprintf(stderr, "binary input must contain triples of doubles\n");
    std::exit(2);
  }
  std::vector<emst::Point3> points(values.size() / 3);
  for (std::size_t i = 0; i < points.size(); ++i) {
    points[i] = {values[3 * i], values[3 * i + 1], values[3 * i + 2]};
  }
  return points;
}

}  // namespace

int main(int argc, char** argv) {
  std::string input_path;
  std::string output_path;
  bool binary_input = false;
  std::uint32_t leaf_size = 16;

  for (int i = 1; i < argc; ++i) {
    std::string argument = argv[i];
    auto next_value = [&](const char* name) -> std::string {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "missing value for %s\n", name);
        std::exit(2);
      }
      return argv[++i];
    };
    if (argument == "--binary") {
      binary_input = true;
    } else if (argument == "--leaf-size") {
      leaf_size = static_cast<std::uint32_t>(
          std::stoul(next_value("--leaf-size")));
    } else if (argument == "--help" || argument == "-h") {
      std::printf(
          "usage: emst_cli [--binary] [--leaf-size K] INPUT [OUTPUT]\n"
          "Text input has one 'x y z' triple per line (commas accepted).\n"
          "Binary input is native-endian triples of IEEE-754 doubles.\n"
          "Output lines are 'u v weight'; summary is written to stderr.\n");
      return 0;
    } else if (input_path.empty()) {
      input_path = argument;
    } else if (output_path.empty()) {
      output_path = argument;
    } else {
      std::fprintf(stderr, "unexpected argument: %s\n", argument.c_str());
      return 2;
    }
  }

  std::vector<emst::Point3> points =
      binary_input ? read_binary_points(input_path)
                   : read_text_points(input_path);
  if (points.empty()) {
    std::fprintf(stderr, "no points read\n");
    return 2;
  }

  emst::Options options;
  options.leaf_size = leaf_size;
  const double start = now_seconds();
  const emst::Result result = emst::compute_emst(points, options);
  const double elapsed = now_seconds() - start;

  std::ofstream output;
  std::ostream* out = &std::cout;
  if (!output_path.empty() && output_path != "-") {
    output.open(output_path);
    if (!output) {
      std::fprintf(stderr, "cannot open output file: %s\n", output_path.c_str());
      return 2;
    }
    out = &output;
  }

  out->precision(17);
  for (const emst::Edge& edge : result.edges) {
    *out << edge.u << ' ' << edge.v << ' ' << edge.weight << '\n';
  }

  std::fprintf(stderr,
               "EMST n=%zu unique=%llu edges=%zu total=%.17g seconds=%.6f "
               "rounds=%llu\n",
               points.size(),
               static_cast<unsigned long long>(result.stats.unique_points),
               result.edges.size(), result.total_weight, elapsed,
               static_cast<unsigned long long>(result.stats.boruvka_rounds));
  return result.edges.size() == points.size() - 1 ? 0 : 1;
}
