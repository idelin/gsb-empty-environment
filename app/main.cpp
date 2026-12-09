#include "gsb/engine.hpp"
#include "gsb/gsb_c.h"
#include "gsb/io.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

long long elapsed_ns(Clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             Clock::now() - start)
      .count();
}

void print_help() {
  std::printf(
      "gsb-cli - high-performance negative-cycle and batch shortest paths\n"
      "\n"
      "Usage:\n"
      "  gsb-cli negcycle [--json] [--component V] <graph-file|->\n"
      "  gsb-cli batch [--component V] [--time] [--checksum] \\\n"
      "                 <graph-file|-> <sources-file|-> [targets-file|->]\n"
      "  gsb-cli components <graph-file|->\n"
      "  gsb-cli version\n"
      "\n"
      "Graph format (text, '#' comments):\n"
      "  n m\n"
      "  u v weight   (m arcs, ids in [0,n), weight decimal int64)\n"
      "Source/target files contain whitespace-separated vertex ids.\n"
      "Batch output per pair: <source> <target> <STATUS> [distance]\n"
      "STATUS is one of FINITE, UNREACHABLE, NEG_INFINITY, OVERFLOW.\n");
}

int fail(const std::string& message) {
  std::fprintf(stderr, "gsb-cli: error: %s\n", message.c_str());
  return 2;
}

bool check_ids(const gsb::Graph& graph, const std::vector<int>& ids,
               const char* label) {
  for (int id : ids) {
    if (!graph.valid_vertex(id)) {
      std::fprintf(stderr,
                   "gsb-cli: error: %s id %d out of range [0,%d)\n", label,
                   id, graph.n());
      return false;
    }
  }
  return true;
}

int command_negcycle(int argc, char** argv) {
  bool json = false;
  int component = -1;
  std::string path;
  for (int i = 0; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--json") {
      json = true;
    } else if (arg == "--component") {
      if (++i >= argc) return fail("--component requires a vertex id");
      component = std::atoi(argv[i]);
    } else if (arg == "-h" || arg == "--help") {
      print_help();
      return 0;
    } else if (path.empty()) {
      path = arg;
    } else {
      return fail("unexpected argument: " + arg);
    }
  }
  if (path.empty()) return fail("missing graph file (use '-' for stdin)");

  gsb::LoadedGraph loaded = gsb::load_graph_text(path);
  if (!loaded.ok) return fail(loaded.error);
  const gsb::Graph& graph = loaded.graph;

  std::vector<unsigned char> mask;
  const std::vector<unsigned char>* mask_ptr = nullptr;
  if (component >= 0) {
    if (!gsb::component_mask(graph, component, mask))
      return fail("component vertex out of range");
    mask_ptr = &mask;
  }

  const auto t0 = Clock::now();
  gsb::NegativeCycle cycle = gsb::find_negative_cycle(graph, mask_ptr);
  const long long ns = elapsed_ns(t0);
  std::fprintf(stderr, "gsb-cli: negcycle analysis %.3f ms\n", ns / 1e6);

  if (!cycle.found) {
    std::printf("NO_NEGATIVE_CYCLE\n");
    return 0;
  }

  if (json) {
    std::printf("{\"negative_cycle\":true,\"verified\":true,\"length\":%d,",
                static_cast<int>(cycle.vertices.size()));
    if (cycle.weight_fits_i64)
      std::printf("\"weight\":%lld,", static_cast<long long>(cycle.weight));
    else
      std::printf("\"weight\":null,\"weight_exact\":\"<int128>\",");
    std::printf("\"vertices\":[");
    for (size_t i = 0; i < cycle.vertices.size(); ++i)
      std::printf("%s%d", i ? "," : "", cycle.vertices[i]);
    std::printf("],\"edge_ids\":[");
    for (size_t i = 0; i < cycle.edge_ids.size(); ++i)
      std::printf("%s%d", i ? "," : "", cycle.edge_ids[i]);
    std::printf("]}\n");
  } else {
    std::printf("%s", gsb::format_cycle(cycle).c_str());
    std::printf("VERIFIED cycle sum = %lld (strictly negative)\n",
                static_cast<long long>(cycle.weight));
    for (size_t i = 0; i < cycle.vertices.size(); ++i) {
      const int eid = cycle.edge_ids[i];
      const gsb::Edge& e = graph.edge(eid);
      std::printf("CYCLE_EDGE %d: %d -> %d weight=%lld\n", eid, e.from, e.to,
                  static_cast<long long>(e.weight));
    }
  }
  return 0;
}

int command_batch(int argc, char** argv) {
  bool time_it = false;
  bool checksum = false;
  int component = -1;
  std::string graph_path, sources_path, targets_path;
  for (int i = 0; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--time") {
      time_it = true;
    } else if (arg == "--checksum") {
      checksum = true;
    } else if (arg == "--component") {
      if (++i >= argc) return fail("--component requires a vertex id");
      component = std::atoi(argv[i]);
    } else if (arg == "-h" || arg == "--help") {
      print_help();
      return 0;
    } else if (graph_path.empty()) {
      graph_path = arg;
    } else if (sources_path.empty()) {
      sources_path = arg;
    } else if (targets_path.empty()) {
      targets_path = arg;
    } else {
      return fail("unexpected argument: " + arg);
    }
  }
  if (graph_path.empty() || sources_path.empty())
    return fail("usage: batch <graph> <sources> [targets]");

  gsb::LoadedGraph loaded = gsb::load_graph_text(graph_path);
  if (!loaded.ok) return fail(loaded.error);
  const gsb::Graph& graph = loaded.graph;

  std::vector<int> sources;
  std::string error;
  if (!gsb::load_int_list(sources_path, sources, error)) return fail(error);
  if (!check_ids(graph, sources, "source")) return 4;

  std::vector<int> targets;
  const std::vector<int>* targets_ptr = nullptr;
  if (!targets_path.empty()) {
    if (!gsb::load_int_list(targets_path, targets, error)) return fail(error);
    if (!check_ids(graph, targets, "target")) return 4;
    targets_ptr = &targets;
  }

  std::vector<unsigned char> mask;
  const std::vector<unsigned char>* mask_ptr = nullptr;
  if (component >= 0) {
    if (!gsb::component_mask(graph, component, mask))
      return fail("component vertex out of range");
    mask_ptr = &mask;
    for (int s : sources)
      if (!mask[s]) return fail("source outside selected component");
    if (targets_ptr != nullptr)
      for (int t : targets)
        if (!mask[t]) return fail("target outside selected component");
  }

  const auto plan_start = Clock::now();
  gsb::Plan plan(graph, mask_ptr);
  const long long plan_ns = elapsed_ns(plan_start);
  if (time_it)
    std::fprintf(stderr,
                 "gsb-cli: plan(analysis+prepare) %.3f ms "
                 "(internal %.3f ms, relax=%lld, cycle=%d)\n",
                 plan_ns / 1e6, plan.elapsed_ns() / 1e6,
                 plan.relaxation_count(),
                 plan.has_negative_cycle() ? 1 : 0);

  long long count_finite = 0, count_unreachable = 0;
  long long count_neg_inf = 0, count_overflow = 0;
  gsb::i128 checksum_value = 0;
  const auto query_start = Clock::now();

  if (checksum) {
    plan.batch(sources, targets_ptr, [&](int, int, gsb::Distance d) {
      switch (d.status) {
        case gsb::DistStatus::Finite:
          ++count_finite;
          checksum_value += static_cast<gsb::i128>(d.value);
          break;
        case gsb::DistStatus::Unreachable:
          ++count_unreachable;
          break;
        case gsb::DistStatus::NegInfinity:
          ++count_neg_inf;
          break;
        case gsb::DistStatus::Overflow:
          ++count_overflow;
          break;
      }
    });
  } else {
    std::FILE* out = stdout;
    plan.batch(sources, targets_ptr, [&](int source, int target,
                                         gsb::Distance d) {
      std::fprintf(out, "%d %d %s", source, target,
                  gsb::status_name(d.status));
      if (d.status == gsb::DistStatus::Finite) {
        std::fprintf(out, " %lld\n", static_cast<long long>(d.value));
        ++count_finite;
      } else {
        std::fputc('\n', out);
        if (d.status == gsb::DistStatus::Unreachable) ++count_unreachable;
        else if (d.status == gsb::DistStatus::NegInfinity) ++count_neg_inf;
        else ++count_overflow;
      }
    });
    std::fflush(out);
  }

  const long long query_ns = elapsed_ns(query_start);
  if (time_it)
    std::fprintf(stderr,
                 "gsb-cli: batch %d sources %.3f ms (%.3f ns/pair)\n",
                 static_cast<int>(sources.size()), query_ns / 1e6,
                 static_cast<double>(query_ns) /
                     std::max<long long>(
                         1, static_cast<long long>(sources.size()) *
                                (targets_ptr ? targets.size() : graph.n())));
  if (checksum) {
    std::printf("CHECKSUM finite=%lld unreachable=%lld neg_inf=%lld "
                "overflow=%lld sum=",
                count_finite, count_unreachable, count_neg_inf,
                count_overflow);
    if (checksum_value >= 0)
      std::printf("%lld\n", static_cast<long long>(checksum_value));
    else
      std::printf("-%lld\n",
                  static_cast<long long>(-checksum_value));
  }
  return 0;
}

int command_components(int argc, char** argv) {
  std::string path;
  for (int i = 0; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "-h" || arg == "--help") {
      print_help();
      return 0;
    }
    if (path.empty()) path = arg;
    else return fail("unexpected argument: " + arg);
  }
  if (path.empty()) return fail("missing graph file (use '-' for stdin)");
  gsb::LoadedGraph loaded = gsb::load_graph_text(path);
  if (!loaded.ok) return fail(loaded.error);
  int count = 0;
  std::vector<int> comp = gsb::weak_components(loaded.graph, nullptr, &count);
  std::vector<long long> sizes(count, 0);
  for (int c : comp) ++sizes[c];
  for (int c = 0; c < count; ++c)
    std::printf("COMPONENT %d size %lld\n", c, sizes[c]);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    print_help();
    return 1;
  }
  const std::string command = argv[1];
  if (command == "version" || command == "--version" || command == "-v") {
    std::printf("%s\n", gsb_version());
    return 0;
  }
  if (command == "help" || command == "--help" || command == "-h") {
    print_help();
    return 0;
  }
  if (command == "negcycle") return command_negcycle(argc - 2, argv + 2);
  if (command == "batch") return command_batch(argc - 2, argv + 2);
  if (command == "components") return command_components(argc - 2, argv + 2);
  std::fprintf(stderr, "gsb-cli: unknown command '%s'\n", command.c_str());
  print_help();
  return 2;
}
