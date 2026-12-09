#include "gsb/color_forest.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace gsb;

namespace {

struct ParsedInstance {
  int vertex_count = 0;
  int color_count = 0;
  std::vector<Edge> edges;
  std::vector<i64> quota;
  Input input;
};

bool read_instance(const std::string& path, bool one_based, ParsedInstance& parsed) {
  std::ifstream stream(path);
  if (!stream) {
    std::cerr << "cannot open instance: " << path << '\n';
    return false;
  }
  if (!(stream >> parsed.vertex_count >> parsed.color_count)) {
    std::cerr << "missing header: expected n color_count\n";
    return false;
  }
  parsed.quota.resize(parsed.color_count);
  for (i64& quota : parsed.quota) {
    if (!(stream >> quota)) {
      std::cerr << "missing quota value\n";
      return false;
    }
  }
  int m = 0;
  stream >> m;
  if (!stream) {
    std::cerr << "missing edge count\n";
    return false;
  }
  parsed.edges.resize(m);
  for (int e = 0; e < m; ++e) {
    Edge& edge = parsed.edges[e];
    if (!(stream >> edge.u >> edge.v >> edge.color >> edge.weight)) {
      std::cerr << "malformed edge " << e << '\n';
      return false;
    }
    if (one_based) {
      --edge.u;
      --edge.v;
      --edge.color;
    }
  }
  parsed.input.vertex_count = parsed.vertex_count;
  parsed.input.color_count = parsed.color_count;
  parsed.input.edges = parsed.edges.data();
  parsed.input.edge_count = m;
  parsed.input.quota = parsed.quota.data();
  std::string error;
  if (!valid_input(parsed.input, &error)) {
    std::cerr << "invalid instance: " << error << '\n';
    return false;
  }
  return true;
}

void print_json(const Input& input, const Options& options, const Result& result,
                const VerifyReport& verify) {
  std::cout << "{\n";
  std::cout << "  \"status\": \"" << status_name(result.status) << "\",\n";
  std::cout << "  \"mode\": \""
            << (options.mode == Mode::MaxWeight ? "max_weight"
                                               : "max_cardinality_then_weight")
            << "\",\n";
  std::cout << "  \"vertex_count\": " << input.vertex_count << ",\n";
  std::cout << "  \"edge_count\": " << input.edge_count << ",\n";
  std::cout << "  \"color_count\": " << input.color_count << ",\n";
  std::cout << "  \"cardinality\": " << result.cardinality << ",\n";
  std::cout << "  \"total\": \"" << to_string_i128(result.total) << "\",\n";
  std::cout << "  \"selected\": [";
  for (size_t i = 0; i < result.selected.size(); ++i) {
    if (i) std::cout << ',';
    std::cout << result.selected[i];
  }
  std::cout << "],\n";
  std::cout << "  \"certificate\": {\n";
  std::cout << "    \"strict_unconstrained\": "
            << (result.strict_unconstrained_certificate ? "true" : "false")
            << ",\n";
  std::cout << "    \"verified\": " << (verify.valid ? "true" : "false") << ",\n";
  std::cout << "    \"reason\": \"" << verify.reason << "\",\n";
  std::cout << "    \"graph_split\": [";
  for (size_t i = 0; i < result.graph_split.size(); ++i) {
    if (i) std::cout << ',';
    std::cout << '"' << to_string_i128(result.graph_split[i]) << '"';
  }
  std::cout << "],\n";
  std::cout << "    \"color_split\": [";
  for (size_t i = 0; i < result.color_split.size(); ++i) {
    if (i) std::cout << ',';
    std::cout << '"' << to_string_i128(result.color_split[i]) << '"';
  }
  std::cout << "]\n";
  std::cout << "  }\n";
  std::cout << "}\n";
}

void print_text(const Result& result, const VerifyReport& verify) {
  std::cout << "status=" << status_name(result.status) << '\n';
  if (!result.error.empty()) std::cout << "error=" << result.error << '\n';
  std::cout << "cardinality=" << result.cardinality << '\n';
  std::cout << "total=" << to_string_i128(result.total) << '\n';
  std::cout << "selected";
  for (int id : result.selected) std::cout << ' ' << id;
  std::cout << '\n';
  if (!result.graph_split.empty()) {
    std::cout << "graph_split";
    for (i128 value : result.graph_split)
      std::cout << ' ' << to_string_i128(value);
    std::cout << '\n';
    std::cout << "color_split";
    for (i128 value : result.color_split)
      std::cout << ' ' << to_string_i128(value);
    std::cout << '\n';
  }
  std::cout << "certificate_verified=" << (verify.valid ? "true" : "false") << '\n';
  if (!verify.reason.empty()) std::cout << "certificate_reason=" << verify.reason << '\n';
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::cerr << "usage: gsb_cli <instance.txt> [--mode max-weight|card] "
                 "[--json] [--one-based] [--no-cert]\n";
    return 2;
  }
  std::string path = argv[1];
  Options options;
  bool json = false;
  bool one_based = false;
  for (int i = 2; i < argc; ++i) {
    std::string argument = argv[i];
    if (argument == "--mode" && i + 1 < argc) {
      std::string mode = argv[++i];
      if (mode == "max-weight") options.mode = Mode::MaxWeight;
      else if (mode == "card") options.mode = Mode::MaxCardinalityThenWeight;
      else {
        std::cerr << "unknown mode: " << mode << '\n';
        return 2;
      }
    } else if (argument == "--json") {
      json = true;
    } else if (argument == "--one-based") {
      one_based = true;
    } else if (argument == "--no-cert") {
      options.produce_certificate = false;
    } else {
      std::cerr << "unknown argument: " << argument << '\n';
      return 2;
    }
  }

  ParsedInstance parsed;
  if (!read_instance(path, one_based, parsed)) return 2;
  Result result = solve(parsed.input, options);
  if (result.status != Status::Ok) {
    std::cerr << "solve failed: " << status_name(result.status) << " "
              << result.error << '\n';
    return 1;
  }
  VerifyReport verify;
  if (!result.graph_split.empty()) {
    if (options.mode == Mode::MaxWeight) {
      verify = verify_certificate(parsed.input, result.selected,
                                  result.graph_split, result.color_split,
                                  Mode::MaxWeight);
    } else {
      verify = verify_certificate(parsed.input, result.selected,
                                  result.graph_split, result.color_split,
                                  Mode::MaxCardinalityThenWeight,
                                  result.cardinality);
    }
    if (!verify.valid) {
      std::cerr << "internal certificate verification failed: "
                << verify.reason << '\n';
      return 1;
    }
  }
  if (json) print_json(parsed.input, options, result, verify);
  else print_text(result, verify);
  return 0;
}
