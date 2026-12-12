#include "roofskel/straight_skeleton.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

bool read_token(std::istream& in, std::string& token) {
  while (in >> token) {
    if (!token.empty() && token.front() == '#') {
      std::string rest;
      std::getline(in, rest);
      continue;
    }
    return true;
  }
  return false;
}

bool read_int(std::istream& in, int& value) {
  std::string token;
  if (!read_token(in, token)) {
    return false;
  }
  try {
    value = std::stoi(token);
  } catch (...) {
    return false;
  }
  return value >= 0;
}

bool read_double(std::istream& in, double& value) {
  std::string token;
  if (!read_token(in, token)) {
    return false;
  }
  try {
    std::size_t used = 0;
    value = std::stod(token, &used);
    return used == token.size();
  } catch (...) {
    return false;
  }
}

void usage() {
  std::puts(
      "Usage: roofskel [input]\n"
      "Input format (whitespace separated):\n"
      "  outer_count x y ...\n"
      "  hole_count\n"
      "  hole_count x y ...   (repeated)\n"
      "  offset_count d ...\n"
      "The keywords OUTER HOLES OFFSETS and comments beginning with # are "
      "also accepted.");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && (std::string(argv[1]) == "-h" ||
                   std::string(argv[1]) == "--help")) {
    usage();
    return EXIT_SUCCESS;
  }
  std::istream* input = &std::cin;
  std::ifstream file;
  if (argc > 1) {
    file.open(argv[1]);
    if (!file) {
      std::fprintf(stderr, "cannot open %s\n", argv[1]);
      return EXIT_FAILURE;
    }
    input = &file;
  }

  roofskel::Polygon poly;
  std::string token;
  int n = 0;
  if (!read_token(*input, token)) {
    usage();
    return EXIT_FAILURE;
  }
  if (token == "OUTER") {
    if (!read_int(*input, n)) {
      std::fprintf(stderr, "invalid OUTER count\n");
      return EXIT_FAILURE;
    }
  } else {
    try {
      n = std::stoi(token);
    } catch (...) {
      std::fprintf(stderr, "invalid input\n");
      return EXIT_FAILURE;
    }
    if (n < 0) {
      std::fprintf(stderr, "negative vertex count\n");
      return EXIT_FAILURE;
    }
  }
  poly.outer.resize(static_cast<std::size_t>(n));
  for (auto& p : poly.outer) {
    if (!read_double(*input, p.x) || !read_double(*input, p.y)) {
      std::fprintf(stderr, "truncated outer ring\n");
      return EXIT_FAILURE;
    }
  }
  int hole_count = 0;
  if (!read_token(*input, token)) {
    std::fprintf(stderr, "missing hole count\n");
    return EXIT_FAILURE;
  }
  if (token == "HOLES") {
    if (!read_int(*input, hole_count)) {
      std::fprintf(stderr, "invalid HOLES count\n");
      return EXIT_FAILURE;
    }
  } else {
    try {
      hole_count = std::stoi(token);
    } catch (...) {
      std::fprintf(stderr, "invalid hole count\n");
      return EXIT_FAILURE;
    }
  }
  for (int h = 0; h < hole_count; ++h) {
    if (!read_int(*input, n)) {
      std::fprintf(stderr, "invalid hole vertex count\n");
      return EXIT_FAILURE;
    }
    std::vector<roofskel::Point> ring(static_cast<std::size_t>(n));
    for (auto& p : ring) {
      if (!read_double(*input, p.x) || !read_double(*input, p.y)) {
        std::fprintf(stderr, "truncated hole ring\n");
        return EXIT_FAILURE;
      }
    }
    poly.holes.push_back(std::move(ring));
  }
  int offset_count = 0;
  if (!read_token(*input, token)) {
    offset_count = 0;
  } else if (token == "OFFSETS") {
    if (!read_int(*input, offset_count)) {
      std::fprintf(stderr, "invalid OFFSETS count\n");
      return EXIT_FAILURE;
    }
  } else {
    try {
      offset_count = std::stoi(token);
    } catch (...) {
      std::fprintf(stderr, "invalid offset count\n");
      return EXIT_FAILURE;
    }
  }
  std::vector<double> offsets(static_cast<std::size_t>(offset_count));
  for (double& d : offsets) {
    if (!read_double(*input, d)) {
      std::fprintf(stderr, "truncated offset list\n");
      return EXIT_FAILURE;
    }
  }

  auto result = roofskel::build(poly, offsets);
  if (!result.ok()) {
    std::fprintf(stderr, "error: %s\n",
                 result.status.message.empty()
                     ? roofskel::error_message(result.status.code)
                     : result.status.message.c_str());
    return EXIT_FAILURE;
  }

  std::printf("OK\n");
  std::printf("COLLAPSE_TIME %.17g\n", result.skeleton.collapse_time);
  std::printf("NODES %zu\n", result.skeleton.nodes.size());
  for (const auto& node : result.skeleton.nodes) {
    std::printf("%zu %.17g %.17g %.17g\n", node.id, node.point.x, node.point.y,
                node.time);
  }
  std::printf("EDGES %zu\n", result.skeleton.edges.size());
  for (const auto& edge : result.skeleton.edges) {
    std::printf("%zu %zu %d %d %.17g %.17g\n", edge.from, edge.to,
                edge.face_left, edge.face_right, edge.birth_time,
                edge.death_time);
  }
  std::printf("OFFSETS %zu\n", result.skeleton.offsets.size());
  for (const auto& off : result.skeleton.offsets) {
    std::printf("DISTANCE %.17g AREA %.17g RINGS %zu\n", off.distance,
                off.area, off.rings.size());
    for (const auto& ring : off.rings) {
      std::printf("RING %zu %.17g\n", ring.vertices.size(),
                  ring.signed_area);
      for (const auto& p : ring.vertices) {
        std::printf("%.17g %.17g\n", p.x, p.y);
      }
    }
  }
  return EXIT_SUCCESS;
}
