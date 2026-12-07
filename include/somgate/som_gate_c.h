/*
 * somgate C ABI - stable embedding surface for binary security gateways.
 *
 * The implementation is pure C++17 (standard library only); this header is
 * usable from C, Go (cgo), Rust (bindgen/ctypes), Python (ctypes), etc.
 *
 * Lifetime: report handles are owned by the caller and must be released with
 * somgate_report_free(). Strings returned by somgate_report_json() must be
 * released with somgate_free_string().
 */

#ifndef SOMGATE_SOM_GATE_C_H
#define SOMGATE_SOM_GATE_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SOMGATE_VERSION_MAJOR 1
#define SOMGATE_VERSION_MINOR 0
#define SOMGATE_VERSION_PATCH 0
#define SOMGATE_VERSION_STRING "1.0.0"

typedef enum somgate_verdict {
    SOMGATE_ACCEPT = 0, /* container passed all audits */
    SOMGATE_REJECT = 1, /* malformed / attack-shaped container */
    SOMGATE_ERROR  = 2  /* local failure (e.g. unreadable file) */
} somgate_verdict_t;

typedef struct somgate_report somgate_report_t;

/* Audit an in-memory buffer. Returns NULL only on allocation failure. */
somgate_report_t* somgate_audit_memory(const uint8_t* data, size_t size);

/* Audit a file path (binary read, never executed). */
somgate_report_t* somgate_audit_file(const char* path);

somgate_verdict_t somgate_report_verdict(const somgate_report_t* report);

/*
 * Return a heap-allocated, NUL-terminated deterministic JSON document.
 * The caller owns the returned pointer and must call somgate_free_string().
 * Returns NULL if report is NULL or allocation fails.
 */
char* somgate_report_json(const somgate_report_t* report);

/* Number of findings in the report (0 if report is NULL). */
int somgate_report_finding_count(const somgate_report_t* report);

/*
 * Stable code of finding `index` (0-based). Returns NULL when index is out
 * of range or report is NULL. The returned pointer is valid until
 * somgate_report_free() and must not be freed by the caller.
 */
const char* somgate_report_code(const somgate_report_t* report, int index);

/* Free a string previously returned by somgate_report_json(). */
void somgate_free_string(char* string);

/* Release a report handle. NULL is accepted. */
void somgate_report_free(somgate_report_t* report);

/* Library version string (static storage). */
const char* somgate_version(void);

#ifdef __cplusplus
}
#endif

#endif /* SOMGATE_SOM_GATE_C_H */
