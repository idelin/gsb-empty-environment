#pragma once

#include "gsb/graph.hpp"

#include <cstdio>
#include <string>
#include <vector>

namespace gsb {

struct LoadedGraph {
  bool ok = false;
  std::string error;
  Graph graph;
};

// Canonical line format:
//   # comment lines / blank lines
//   n m
//   u v w          (m arcs; u,v in [0,n); w is a decimal signed int64)
// A path of "-" or empty reads standard input.
LoadedGraph load_graph_text(const std::string& path);
LoadedGraph load_graph_file(FILE* input);

// Reads whitespace-separated integers (comments with '#', blank lines).
// Returns false with an error message on parse/range problems.
bool load_int_list(const std::string& path, std::vector<int>& values,
                   std::string& error);
bool load_int_list_file(FILE* input, std::vector<int>& values,
                        std::string& error);

// Parses a decimal signed 64-bit integer from a C string pointer.  Advances
// `cursor` past the number.  Returns false on overflow or malformed input.
bool parse_i64(const char*& cursor, i64& value);

// Writes the canonical graph text format.
bool write_graph_text(const Graph& graph, const std::string& path,
                      std::string* error = nullptr);

}  // namespace gsb
