#include "gsb/gsb_c.h"

#include "gsb/engine.hpp"
#include "gsb/io.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

struct gsb_graph {
  int vertex_count = 0;
  bool built = false;
  std::vector<gsb::Edge> edges;
  gsb::Graph graph;
};

struct gsb_plan {
  std::vector<unsigned char> mask_storage;
  std::unique_ptr<gsb::Plan> plan;
};

namespace {

int map_status(gsb::DistStatus status) {
  switch (status) {
    case gsb::DistStatus::Finite:
      return GSB_FINITE;
    case gsb::DistStatus::Unreachable:
      return GSB_UNREACHABLE;
    case gsb::DistStatus::NegInfinity:
      return GSB_NEG_INFINITY;
    case gsb::DistStatus::Overflow:
      return GSB_OVERFLOW;
  }
  return GSB_UNREACHABLE;
}

}  // namespace

extern "C" const char* gsb_version(void) { return "gsb-graph 1.0.0"; }

extern "C" gsb_graph* gsb_graph_new(int vertex_count) {
  if (vertex_count < 0) return nullptr;
  auto* handle = new (std::nothrow) gsb_graph;
  if (handle == nullptr) return nullptr;
  handle->vertex_count = vertex_count;
  return handle;
}

extern "C" int gsb_graph_add_edge(gsb_graph* graph, int from, int to,
                                 int64_t weight) {
  if (graph == nullptr || graph->built) return GSB_ERR_INVALID_ARGUMENT;
  if (from < 0 || from >= graph->vertex_count || to < 0 ||
      to >= graph->vertex_count)
    return GSB_ERR_OUT_OF_RANGE;
  graph->edges.push_back(gsb::Edge{from, to, weight});
  return GSB_OK;
}

extern "C" int gsb_graph_build(gsb_graph* graph) {
  if (graph == nullptr) return GSB_ERR_INVALID_ARGUMENT;
  if (graph->built) return GSB_OK;
  std::string error;
  if (!gsb::Graph::Create(graph->vertex_count, std::move(graph->edges),
                         graph->graph, &error)) {
    return GSB_ERR_MALFORMED;
  }
  graph->built = true;
  return GSB_OK;
}

extern "C" void gsb_graph_free(gsb_graph* graph) { delete graph; }

extern "C" int gsb_graph_vertex_count(const gsb_graph* graph) {
  return graph == nullptr ? -1 : graph->vertex_count;
}

extern "C" int gsb_graph_edge_count(const gsb_graph* graph) {
  return graph == nullptr ? -1 : static_cast<int>(graph->edges.size());
}

extern "C" int gsb_find_negative_cycle(const gsb_graph* graph,
                                       gsb_cycle* out) {
  if (graph == nullptr || out == nullptr || !graph->built)
    return GSB_ERR_INVALID_ARGUMENT;
  std::memset(out, 0, sizeof(*out));
  const gsb::NegativeCycle cycle = gsb::find_negative_cycle(graph->graph);
  if (!cycle.found) return GSB_OK;

  out->found = 1;
  out->verified = cycle.verified ? 1 : 0;
  out->weight = cycle.weight;
  out->weight_fits = cycle.weight_fits_i64 ? 1 : 0;
  out->length = static_cast<int>(cycle.vertices.size());
  out->vertices = new (std::nothrow) int[out->length];
  out->edge_ids = new (std::nothrow) int[out->length];
  if (out->vertices == nullptr || out->edge_ids == nullptr) {
    delete[] out->vertices;
    delete[] out->edge_ids;
    out->vertices = nullptr;
    out->edge_ids = nullptr;
    return GSB_ERR_ALLOC;
  }
  std::memcpy(out->vertices, cycle.vertices.data(),
              static_cast<size_t>(out->length) * sizeof(int));
  std::memcpy(out->edge_ids, cycle.edge_ids.data(),
              static_cast<size_t>(out->length) * sizeof(int));
  return GSB_OK;
}

extern "C" void gsb_cycle_free(gsb_cycle* cycle) {
  if (cycle == nullptr) return;
  delete[] cycle->vertices;
  delete[] cycle->edge_ids;
  std::memset(cycle, 0, sizeof(*cycle));
}

extern "C" gsb_plan* gsb_plan_new(const gsb_graph* graph,
                                  const unsigned char* active_mask) {
  if (graph == nullptr || !graph->built) return nullptr;
  auto* plan = new (std::nothrow) gsb_plan;
  if (plan == nullptr) return nullptr;
  const std::vector<unsigned char>* mask_ptr = nullptr;
  if (active_mask != nullptr) {
    plan->mask_storage.assign(static_cast<size_t>(graph->vertex_count), 0);
    std::memcpy(plan->mask_storage.data(), active_mask,
                static_cast<size_t>(graph->vertex_count));
    mask_ptr = &plan->mask_storage;
  }
  plan->plan = std::make_unique<gsb::Plan>(graph->graph, mask_ptr);
  return plan;
}

extern "C" void gsb_plan_free(gsb_plan* plan) { delete plan; }

extern "C" int gsb_plan_has_negative_cycle(const gsb_plan* plan) {
  return plan != nullptr && plan->plan->has_negative_cycle() ? 1 : 0;
}

extern "C" int gsb_batch(const gsb_plan* plan, const int* sources,
                         int source_count, const int* targets,
                         int target_count, gsb_batch_result* out) {
  if (plan == nullptr || out == nullptr || sources == nullptr ||
      source_count <= 0)
    return GSB_ERR_INVALID_ARGUMENT;
  if (target_count > 0 && targets == nullptr)
    return GSB_ERR_INVALID_ARGUMENT;
  const int n = plan->plan->graph().n();
  const int width = target_count > 0 ? target_count : n;

  auto masked_ok = [&](int v) {
    return v >= 0 && v < n &&
           (plan->mask_storage.empty() || plan->mask_storage[v] != 0);
  };
  for (int i = 0; i < source_count; ++i)
    if (!masked_ok(sources[i])) return GSB_ERR_OUT_OF_RANGE;
  if (target_count > 0 && targets != nullptr)
    for (int i = 0; i < target_count; ++i)
      if (targets[i] < 0 || targets[i] >= n) return GSB_ERR_OUT_OF_RANGE;

  std::memset(out, 0, sizeof(*out));
  out->source_count = source_count;
  out->target_count = width;
  out->vertex_count = n;
  out->rows = new (std::nothrow) gsb_distance[static_cast<size_t>(
      source_count) * static_cast<size_t>(width)];
  if (out->rows == nullptr) return GSB_ERR_ALLOC;

  std::vector<int> target_vec;
  const std::vector<int>* target_ptr = nullptr;
  if (target_count > 0 && targets != nullptr) {
    target_vec.assign(targets, targets + target_count);
    target_ptr = &target_vec;
  }
  std::vector<gsb::i64> values(width);
  std::vector<gsb::DistStatus> status(width);

  for (int s = 0; s < source_count; ++s) {
    plan->plan->compute_row(sources[s], target_ptr, values.data(),
                            status.data());
    gsb_distance* row =
        out->rows + static_cast<size_t>(s) * static_cast<size_t>(width);
    for (int t = 0; t < width; ++t) {
      row[t].status = map_status(status[t]);
      row[t].value = values[t];
    }
  }
  return GSB_OK;
}

extern "C" void gsb_batch_result_free(gsb_batch_result* result) {
  if (result == nullptr) return;
  delete[] result->rows;
  std::memset(result, 0, sizeof(*result));
}

extern "C" int gsb_run_file(const char* graph_path, const char* sources_path,
                            const char* targets_path, int print_output) {
  const std::string gp = graph_path != nullptr ? graph_path : "-";
  gsb::LoadedGraph loaded = gsb::load_graph_text(gp);
  if (!loaded.ok) {
    std::fprintf(stderr, "gsb: %s\n", loaded.error.c_str());
    return GSB_ERR_MALFORMED;
  }
  std::vector<int> sources;
  std::string error;
  if (!gsb::load_int_list(sources_path != nullptr ? sources_path : "-",
                          sources, error)) {
    std::fprintf(stderr, "gsb: %s\n", error.c_str());
    return GSB_ERR_MALFORMED;
  }
  std::vector<int> targets;
  const std::vector<int>* target_ptr = nullptr;
  if (targets_path != nullptr) {
    if (!gsb::load_int_list(targets_path, targets, error)) {
      std::fprintf(stderr, "gsb: %s\n", error.c_str());
      return GSB_ERR_MALFORMED;
    }
    target_ptr = &targets;
  }
  const gsb::Plan plan(loaded.graph);
  if (plan.has_negative_cycle()) {
    std::fprintf(stderr, "gsb: graph contains a negative cycle; use the "
                         "negcycle command for the witness\n");
    return GSB_ERR_MALFORMED;
  }
  if (print_output) {
    plan.batch(sources, target_ptr, [&](int source, int target,
                                        gsb::Distance d) {
      std::printf("%d %d %s", source, target, gsb::status_name(d.status));
      if (d.status == gsb::DistStatus::Finite)
        std::printf(" %lld\n", static_cast<long long>(d.value));
      else
        std::putchar('\n');
    });
  }
  return GSB_OK;
}
