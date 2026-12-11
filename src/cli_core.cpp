#include "gsb/cli.hpp"

#include "gsb/graph.hpp"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace gsb {

namespace {

void printUsage(std::ostream& out) {
  out <<
         "Usage:\n"
         "  gsb_canonical canonical <graph-file> [options]\n"
         "  gsb_canonical compare <graph-a> <graph-b> [options]\n"
         "\n"
         "Graph text format:\n"
         "  GSB-GRAPH-V1\n"
         "  <vertex-count> <edge-count>\n"
         "  <color for vertex 0> ... <color for vertex N-1>\n"
         "  <u> <v>\n"
         "  ...\n"
         "The first line may instead be '<vertex-count> <edge-count>'.\n"
         "\n"
         "Options:\n"
         "  --duplicates dedup|error   Duplicate undirected edges (default: dedup)\n"
         "  --self-loops reject|remove Self-loops (default: reject)\n"
         "  --format json|text         Output format (default: json)\n";
}

LoadResult parseGraphFile(const std::string& path,
                          const LoadOptions& options) {
  std::ifstream input(path);
  if (!input) {
    LoadResult result;
    result.error = "cannot open graph file: " + path;
    return result;
  }

  std::string firstToken;
  input >> firstToken;
  if (!input) {
    LoadResult result;
    result.error = "empty graph file: " + path;
    return result;
  }

  GraphInput graphInput;
  if (firstToken == "GSB-GRAPH-V1") {
    input >> graphInput.vertexCount;
    std::uint64_t edgeCount = 0;
    input >> edgeCount;
    if (!input) {
      LoadResult result;
      result.error = "missing vertex/edge counts in " + path;
      return result;
    }
    graphInput.edges.resize(static_cast<std::size_t>(edgeCount));
  } else {
    try {
      std::size_t consumed = 0;
      unsigned long long n = std::stoull(firstToken, &consumed);
      if (consumed != firstToken.size()) throw std::exception();
      graphInput.vertexCount = static_cast<std::uint32_t>(n);
    } catch (...) {
      LoadResult result;
      result.error = "invalid vertex count in " + path;
      return result;
    }
    std::uint64_t edgeCount = 0;
    input >> edgeCount;
    if (!input) {
      LoadResult result;
      result.error = "missing edge count in " + path;
      return result;
    }
    graphInput.edges.resize(static_cast<std::size_t>(edgeCount));
  }

  graphInput.colors.resize(graphInput.vertexCount);
  for (ColorId& color : graphInput.colors) {
    input >> color;
    if (!input) {
      LoadResult result;
      result.error = "missing vertex color in " + path;
      return result;
    }
  }

  for (auto& edge : graphInput.edges) {
    input >> edge.first >> edge.second;
    if (!input) {
      LoadResult result;
      result.error = "missing edge endpoints in " + path;
      return result;
    }
  }

  if (!input.eof()) {
    std::string extra;
    input >> extra;
    if (input) {
      LoadResult result;
      result.error = "unexpected trailing data in " + path;
      return result;
    }
  }

  return Graph::load(graphInput, options);
}

std::string joinU32(const std::vector<VertexId>& values) {
  std::ostringstream out;
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i) out << ',';
    out << values[i];
  }
  return out.str();
}

void writeCanonicalJson(std::ostream& out, const CanonicalResult& result) {
  out << "{\"ok\":" << (result.ok ? "true" : "false");
  if (!result.ok) {
    out << ",\"error\":\"";
    for (char c : result.error) {
      if (c == '"' || c == '\\') out << '\\';
      out << c;
    }
    out << "\"}";
    return;
  }
  out << ",\"vertex_count\":" << result.canonicalOrder.size();
  out << ",\"edge_count\":" << result.canonicalEdges.size();
  out << ",\"automorphism_order\":\"" << result.automorphismOrder.decimal()
      << "\"";
  out << ",\"search_nodes\":" << result.searchNodes;
  out << ",\"leaf_count\":" << result.leafCount;
  out << ",\"elapsed_seconds\":" << result.elapsedSeconds;
  out << ",\"canonical_order\":[" << joinU32(result.canonicalOrder) << ']';
  out << ",\"canonical_rank\":[" << joinU32(result.canonicalRank) << ']';
  out << ",\"canonical_colors\":[";
  for (std::size_t i = 0; i < result.canonicalColors.size(); ++i) {
    if (i) out << ',';
    out << result.canonicalColors[i];
  }
  out << "],\"canonical_edges\":[";
  for (std::size_t i = 0; i < result.canonicalEdges.size(); ++i) {
    std::uint64_t packed = result.canonicalEdges[i];
    if (i) out << ',';
    out << '[' << static_cast<std::uint32_t>(packed >> 32) << ','
        << static_cast<std::uint32_t>(packed & 0xffffffffULL) << ']';
  }
  out << "]}";
}

int handleCanonical(const std::vector<std::string>& files,
                    const LoadOptions& loadOptions, bool jsonFormat) {
  if (files.size() != 1) {
    printUsage(std::cerr);
    return 2;
  }
  LoadResult loaded = parseGraphFile(files[0], loadOptions);
  if (!loaded.ok) {
    if (jsonFormat) {
      std::cout << "{\"ok\":false,\"error\":\"";
      for (char c : loaded.error) {
        if (c == '"' || c == '\\') std::cout << '\\';
        std::cout << c;
      }
      std::cout << "\"}\n";
    } else {
      std::cerr << "error: " << loaded.error << '\n';
    }
    return 2;
  }

  CanonicalResult result = canonicalize(loaded.graph);
  if (!result.ok) {
    std::cerr << "error: " << result.error << '\n';
    return 1;
  }
  if (jsonFormat) {
    writeCanonicalJson(std::cout, result);
    std::cout << '\n';
  } else {
    std::cout << "status=ok\n";
    std::cout << "vertices=" << result.canonicalOrder.size() << '\n';
    std::cout << "edges=" << result.canonicalEdges.size() << '\n';
    std::cout << "automorphism_order=" << result.automorphismOrder.decimal()
              << '\n';
    std::cout << "canonical_order=" << joinU32(result.canonicalOrder)
              << '\n';
  }
  return 0;
}

int handleCompare(const std::vector<std::string>& files,
                  const LoadOptions& loadOptions, bool jsonFormat) {
  if (files.size() != 2) {
    printUsage(std::cerr);
    return 2;
  }
  LoadResult left = parseGraphFile(files[0], loadOptions);
  if (!left.ok) {
    std::cerr << "left input error: " << left.error << '\n';
    return 2;
  }
  LoadResult right = parseGraphFile(files[1], loadOptions);
  if (!right.ok) {
    std::cerr << "right input error: " << right.error << '\n';
    return 2;
  }

  CompareResult comparison = compareGraphs(left.graph, right.graph);
  if (!comparison.ok) {
    std::cerr << "error: " << comparison.error << '\n';
    return 1;
  }
  if (!jsonFormat) {
    std::cout << "status=" << comparison.status << '\n';
    if (comparison.isomorphic) {
      std::cout << "certificate=" << joinU32(comparison.certificate) << '\n';
    }
    std::cout << "left_automorphism_order="
              << comparison.left.automorphismOrder.decimal() << '\n';
    std::cout << "right_automorphism_order="
              << comparison.right.automorphismOrder.decimal() << '\n';
    return 0;
  }

  std::cout << "{\"ok\":true,\"isomorphic\":"
            << (comparison.isomorphic ? "true" : "false")
            << ",\"status\":\"" << comparison.status << "\",\"certificate\":["
            << joinU32(comparison.certificate) << "],\"left\":";
  writeCanonicalJson(std::cout, comparison.left);
  std::cout << ",\"right\":";
  writeCanonicalJson(std::cout, comparison.right);
  std::cout << "}\n";
  return 0;
}

}  // namespace

int runCli(int argc, char** argv) {
  if (argc < 2 || std::string(argv[1]) == "--help" ||
      std::string(argv[1]) == "-h") {
    printUsage(std::cout);
    return argc < 2 ? 2 : 0;
  }

  std::string command = argv[1];
  LoadOptions loadOptions;
  bool jsonFormat = true;
  std::vector<std::string> files;

  for (int i = 2; i < argc; ++i) {
    std::string argument = argv[i];
    if (argument == "--duplicates") {
      if (++i >= argc) {
        std::cerr << "--duplicates requires a value\n";
        return 2;
      }
      std::string value = argv[i];
      if (value == "dedup") {
        loadOptions.duplicateEdges = DuplicateEdgePolicy::Deduplicate;
      } else if (value == "error") {
        loadOptions.duplicateEdges = DuplicateEdgePolicy::Reject;
      } else {
        std::cerr << "invalid --duplicates value\n";
        return 2;
      }
    } else if (argument == "--self-loops") {
      if (++i >= argc) {
        std::cerr << "--self-loops requires a value\n";
        return 2;
      }
      std::string value = argv[i];
      if (value == "reject") {
        loadOptions.selfLoops = SelfLoopPolicy::Reject;
      } else if (value == "remove") {
        loadOptions.selfLoops = SelfLoopPolicy::Remove;
      } else {
        std::cerr << "invalid --self-loops value\n";
        return 2;
      }
    } else if (argument == "--format") {
      if (++i >= argc) {
        std::cerr << "--format requires a value\n";
        return 2;
      }
      jsonFormat = std::string(argv[i]) == "json";
    } else if (argument.rfind("--", 0) == 0) {
      std::cerr << "unknown option: " << argument << '\n';
      return 2;
    } else {
      files.push_back(argument);
    }
  }

  if (command == "canonical") {
    return handleCanonical(files, loadOptions, jsonFormat);
  }
  if (command == "compare") {
    return handleCompare(files, loadOptions, jsonFormat);
  }
  std::cerr << "unknown command: " << command << '\n';
  printUsage(std::cerr);
  return 2;
}

}  // namespace gsb
