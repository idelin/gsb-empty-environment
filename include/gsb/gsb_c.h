/*
 * Stable C ABI for the GSB negative-cycle / batch shortest-path module.
 *
 * All handles are opaque.  The library is single-threaded per handle; use one
 * gsb_graph / plan per thread or external synchronization.
 */
#ifndef GSB_C_H
#define GSB_C_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GSB_OK 0
#define GSB_ERR_INVALID_ARGUMENT -1
#define GSB_ERR_OUT_OF_RANGE -2
#define GSB_ERR_MALFORMED -3
#define GSB_ERR_ALLOC -4

/* Distance status codes (mirror gsb::DistStatus). */
enum gsb_dist_status {
  GSB_FINITE = 0,
  GSB_UNREACHABLE = 1,
  GSB_NEG_INFINITY = 2,
  GSB_OVERFLOW = 3
};

typedef struct gsb_graph gsb_graph;
typedef struct gsb_plan gsb_plan;

typedef struct gsb_cycle {
  int found;          /* 1 if a verified strictly-negative cycle exists */
  int verified;       /* always 1 when found is 1 */
  int64_t weight;     /* exact cycle sum when it fits int64 */
  int weight_fits;    /* 0 when the exact sum exceeds int64 range */
  int length;         /* number of vertices / edges */
  int* vertices;      /* length; vertices[i] -> vertices[(i+1)%length] */
  int* edge_ids;      /* length; original edge id of each cycle arc */
} gsb_cycle;

typedef struct gsb_distance {
  int status;         /* enum gsb_dist_status */
  int64_t value;      /* valid when status == GSB_FINITE */
} gsb_distance;

typedef struct gsb_batch_result {
  int source_count;
  int target_count;   /* number of targets per source; equals n when targets NULL */
  int vertex_count;
  gsb_distance* rows; /* source_count * target_count, row-major */
} gsb_batch_result;

const char* gsb_version(void);

/* Graph construction: add edges then call gsb_graph_build.  Edge endpoints
 * must be in [0, n).  Adding after build is not supported. */
gsb_graph* gsb_graph_new(int vertex_count);
int gsb_graph_add_edge(gsb_graph* graph, int from, int to, int64_t weight);
int gsb_graph_build(gsb_graph* graph);
void gsb_graph_free(gsb_graph* graph);
int gsb_graph_vertex_count(const gsb_graph* graph);
int gsb_graph_edge_count(const gsb_graph* graph);

/* Analyze the whole graph for a strictly negative cycle.  On GSB_OK the
 * caller owns `cycle` and must release it with gsb_cycle_free (even when
 * cycle.found == 0). */
int gsb_find_negative_cycle(const gsb_graph* graph, gsb_cycle* cycle);
void gsb_cycle_free(gsb_cycle* cycle);

/* Create a reusable plan (runs detection + Johnson/topology preparation).
 * active_mask may be NULL (whole graph) or n bytes. */
gsb_plan* gsb_plan_new(const gsb_graph* graph,
                       const unsigned char* active_mask);
void gsb_plan_free(gsb_plan* plan);
int gsb_plan_has_negative_cycle(const gsb_plan* plan);

/* Batch distances.  When targets is NULL/0, every vertex is a target.
 * `out` is allocated by the library; release with gsb_batch_result_free. */
int gsb_batch(const gsb_plan* plan, const int* sources, int source_count,
              const int* targets, int target_count,
              gsb_batch_result* out);
void gsb_batch_result_free(gsb_batch_result* result);

/* Convenience one-shot: graph from the canonical text file ("-" = stdin). */
int gsb_run_file(const char* graph_path, const char* sources_path,
                 const char* targets_path, int print_output);

#ifdef __cplusplus
}
#endif

#endif /* GSB_C_H */
