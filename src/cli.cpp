#include "geodesic/geodesic.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct Mesh {
  std::vector<geodesic::Vec3> vertices;
  std::vector<geodesic::Triangle> triangles;
};

bool loadObj(const char* path, Mesh& mesh) {
  std::ifstream in(path);
  if (!in) return false;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream ss(line);
    std::string tag;
    ss >> tag;
    if (tag == "v") {
      geodesic::Vec3 p;
      if (!(ss >> p.x >> p.y >> p.z)) return false;
      mesh.vertices.push_back(p);
    } else if (tag == "f") {
      std::vector<std::uint32_t> face;
      std::string token;
      while (ss >> token) {
        const std::size_t slash = token.find('/');
        if (slash != std::string::npos) token.resize(slash);
        int index = 0;
        const auto result = std::from_chars(
            token.data(), token.data() + token.size(), index);
        if (result.ec != std::errc() || index == 0) return false;
        if (index < 0) {
          index = static_cast<int>(mesh.vertices.size()) + index + 1;
        }
        if (index <= 0 ||
            static_cast<std::size_t>(index) > mesh.vertices.size())
          return false;
        face.push_back(static_cast<std::uint32_t>(index - 1));
      }
      if (face.size() < 3) return false;
      for (std::size_t i = 1; i + 1 < face.size(); ++i) {
        mesh.triangles.push_back({face[0], face[i], face[i + 1]});
      }
    }
  }
  return !mesh.vertices.empty() && !mesh.triangles.empty();
}

void usage() {
  std::fprintf(
      stderr,
      "usage:\n"
      "  geodesic_cli mesh.obj --source V [--source V ...]\n"
      "  geodesic_cli mesh.obj --from V --to V\n"
      "Vertices are zero-based OBJ vertex indices.\n");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    usage();
    return 2;
  }
  Mesh mesh;
  if (!loadObj(argv[1], mesh)) {
    std::fprintf(stderr, "could not read OBJ mesh: %s\n", argv[1]);
    return 2;
  }

  std::vector<std::uint32_t> sources;
  long from = -1;
  long to = -1;
  for (int i = 2; i < argc; ++i) {
    const std::string_view arg = argv[i];
    auto next = [&]() -> const char* {
      if (i + 1 >= argc) return nullptr;
      return argv[++i];
    };
    if (arg == "--source") {
      const char* value = next();
      if (!value) {
        usage();
        return 2;
      }
      char* end = nullptr;
      const long v = std::strtol(value, &end, 10);
      if (!end || *end != '\0' || v < 0) {
        usage();
        return 2;
      }
      sources.push_back(static_cast<std::uint32_t>(v));
    } else if (arg == "--from") {
      const char* value = next();
      if (!value) {
        usage();
        return 2;
      }
      from = std::strtol(value, nullptr, 10);
    } else if (arg == "--to") {
      const char* value = next();
      if (!value) {
        usage();
        return 2;
      }
      to = std::strtol(value, nullptr, 10);
    } else if (arg == "--help" || arg == "-h") {
      usage();
      return 0;
    } else {
      usage();
      return 2;
    }
  }

  geodesic::SurfaceGeodesic geo(mesh.vertices, mesh.triangles);
  if (geo.status() != geodesic::Status::ok) {
    std::fprintf(stderr, "mesh error: %s\n", geo.message().c_str());
    return 1;
  }

  if (from >= 0 || to >= 0) {
    if (from < 0 || to < 0) {
      usage();
      return 2;
    }
    auto result = geo.shortestPath(
        geodesic::PointOnSurface::fromVertex(static_cast<std::uint32_t>(from)),
        geodesic::PointOnSurface::fromVertex(static_cast<std::uint32_t>(to)));
    if (result.status != geodesic::Status::ok) {
      std::fprintf(stderr, "path error: %s\n", result.message.c_str());
      return 1;
    }
    std::printf("length %.17g\n", result.length);
    for (const geodesic::Vec3& p : result.points) {
      std::printf("%.17g %.17g %.17g\n", p.x, p.y, p.z);
    }
    return 0;
  }

  if (sources.empty()) {
    usage();
    return 2;
  }
  auto distances = geo.computeDistancesFromVertices(sources);
  if (distances.status != geodesic::Status::ok) {
    std::fprintf(stderr, "distance error: %s\n", distances.message.c_str());
    return 1;
  }
  for (std::size_t i = 0; i < distances.distances.size(); ++i) {
    if (distances.reachable[i]) {
      std::printf("%zu %.17g\n", i, distances.distances[i]);
    } else {
      std::printf("%zu unreachable\n", i);
    }
  }
  return 0;
}
