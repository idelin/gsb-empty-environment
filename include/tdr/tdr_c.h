/*
 * tdr_c.h — Stable C ABI for the time-dependent routing module.
 *
 * The C++ API is in tdr/tdr.hpp; this header lets a C++ host (or any FFI
 * caller) embed the engine without relying on C++ ABI details. All times
 * are double precision seconds on the network clock.
 */
#ifndef TDR_C_H
#define TDR_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TDR_API

typedef struct tdr_router tdr_router;

/* Status codes returned by the single-query entry points (mirror
 * tdr::StatusCode): 0 ok, 1 invalid argument, 2 bad vertex,
 * 3 bad breakpoints, 4 negative travel time, 5 malformed network,
 * 6 unreachable, 7 io error, 8 internal. */

/* Load a TDR-TEXT-1 or TDRBIN1 network file (auto-detected). Returns NULL
 * on failure; err_buf (if non-NULL) receives a NUL-terminated message. */
TDR_API tdr_router *tdr_router_load(const char *path, char *err_buf,
                                    size_t err_len);

/* Load a TDR-TEXT-1 network from an in-memory buffer. */
TDR_API tdr_router *tdr_router_load_text(const char *text, size_t len,
                                          char *err_buf, size_t err_len);

TDR_API void tdr_router_destroy(tdr_router *handle);

/* Build ALT landmarks (recommended 8; 0 disables the heuristic). */
TDR_API void tdr_router_build_landmarks(tdr_router *handle, int landmark_count);

/* Exact-departure earliest-arrival query. On success *out_arrival and
 * *out_duration are set. If json_buf/json_len are non-NULL the full
 * RouteResult JSON (path + per-node waits) is written, truncated safely.
 * Returns 0 on Ok, otherwise a TDR status code. */
TDR_API int tdr_earliest(tdr_router *handle, uint32_t src, uint32_t dst,
                         double departure, double *out_arrival,
                         double *out_duration, char *json_buf,
                         size_t json_len);

/* Optimal-departure query over [lo, hi] minimising trip duration.
 * *out_departure receives the chosen x*, *out_duration the minimum duration.
 * Returns 0 on Ok, otherwise a TDR status code. */
TDR_API int tdr_optimal(tdr_router *handle, uint32_t src, uint32_t dst,
                        double lo, double hi, double *out_departure,
                        double *out_duration, char *json_buf, size_t json_len);

/* Run a batch encoded in the TDR query line format (E/O records). Returns a
 * NUL-terminated JSON array string allocated with malloc; release with
 * tdr_free. Returns NULL on a parse/load failure (message via stderr). */
TDR_API char *tdr_batch_text_alloc(tdr_router *handle, const char *queries,
                                   size_t len);

TDR_API void tdr_free(void *ptr);

TDR_API const char *tdr_version(void);

#ifdef __cplusplus
}
#endif

#endif /* TDR_C_H */
