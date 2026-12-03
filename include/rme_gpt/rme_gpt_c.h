/*
 * rme_gpt_c.h - C ABI for the rme_gpt ARM RME GPT verification library.
 *
 * This header is intended for trusted firmware monitors written in C
 * (e.g. TF-A EL3 firmware). It exposes the same verification engine as the
 * C++17 API through a stable, allocation-light interface. The monitor calls
 * rme_gpt_verify_mappings() before programming GPT entries / enabling the
 * Granule Protection Check; a non-zero report->ok value means the candidate
 * configuration is safe to commit.
 *
 * The header is valid C11 and C++17.
 */

#ifndef RME_GPT_RME_GPT_C_H
#define RME_GPT_RME_GPT_C_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RME_GPT_VERSION_MAJOR 1
#define RME_GPT_VERSION_MINOR 0
#define RME_GPT_VERSION_PATCH 0
#define RME_GPT_VERSION_STRING "1.0.0"

/* Return codes for the ABI functions themselves (not verification verdicts). */
typedef enum rme_gpt_status {
    RME_GPT_STATUS_OK = 0,
    RME_GPT_STATUS_EINVAL = -1,  /* Null pointer / bad argument */
    RME_GPT_STATUS_ENOMEM = -2   /* Allocation failure */
} rme_gpt_status_t;

/*
 * PAS identifiers. The numeric order matches rme_gpt::Pas in the C++ API.
 * The architectural 2-bit GPI wire encoding differs; use
 * rme_gpt_gpi_encoding() when emitting raw descriptor words.
 */
typedef enum rme_gpt_pas {
    RME_GPT_PAS_ROOT = 0,
    RME_GPT_PAS_SECURE = 1,
    RME_GPT_PAS_NON_SECURE = 2,
    RME_GPT_PAS_REALM = 3
} rme_gpt_pas_t;

typedef enum rme_gpt_level {
    RME_GPT_LEVEL_AUTO = 0,      /* Resolved to PGS granule granularity */
    RME_GPT_LEVEL_L0_BLOCK = 1,  /* Whole L0 region block descriptor */
    RME_GPT_LEVEL_L1_PAGE = 2    /* PGS-sized L1 granule descriptor */
} rme_gpt_level_t;

typedef enum rme_gpt_memory_type {
    RME_GPT_MEM_NORMAL = 0,
    RME_GPT_MEM_DEVICE = 1
} rme_gpt_memory_type_t;

typedef enum rme_gpt_access {
    RME_GPT_ACCESS_READ_ONLY = 0,
    RME_GPT_ACCESS_READ_WRITE = 1
} rme_gpt_access_t;

typedef enum rme_gpt_severity {
    RME_GPT_SEVERITY_ERROR = 0,
    RME_GPT_SEVERITY_WARNING = 1,
    RME_GPT_SEVERITY_INFO = 2
} rme_gpt_severity_t;

/* Diagnostic codes; values match rme_gpt::IssueCode exactly. */
typedef enum rme_gpt_code {
    RME_GPT_CODE_NONE = 0,
    RME_GPT_CODE_GEOMETRY_ERROR = 1,
    RME_GPT_CODE_ALIGNMENT_ERROR = 2,
    RME_GPT_CODE_RANGE_ERROR = 3,
    RME_GPT_CODE_INVALID_REGION = 4,
    RME_GPT_CODE_DOMAIN_OVERLAP = 5,
    RME_GPT_CODE_CROSS_LEVEL_ALIAS = 6,
    RME_GPT_CODE_DUPLICATE_MAPPING = 7,
    RME_GPT_CODE_HIERARCHY_CONFLICT = 8,
    RME_GPT_CODE_STRUCTURAL_ERROR = 9,
    RME_GPT_CODE_ATTRIBUTE_CONFLICT = 10,
    RME_GPT_CODE_ATTRIBUTE_POLICY_VIOLATION = 11,
    RME_GPT_CODE_TABLE_MEMORY_VIOLATION = 12,
    RME_GPT_CODE_AUTHORIZATION_DENIED = 13,
    RME_GPT_CODE_INVALID_DESCRIPTOR = 14,
    RME_GPT_CODE_CONFIGURATION_EMPTY = 15,
    RME_GPT_CODE_INTERNAL_ERROR = 16,
    RME_GPT_CODE_UNCOVERED_GRANULES = 17
} rme_gpt_code_t;

/* One candidate mapping / descriptor range. */
typedef struct rme_gpt_mapping {
    uint64_t base;
    uint64_t size;
    int pas;                 /* rme_gpt_pas_t */
    int level;               /* rme_gpt_level_t */
    int memory_type;         /* rme_gpt_memory_type_t */
    int access;              /* rme_gpt_access_t */
    int executable;          /* 0/1 */
    int shareable;           /* 0/1 */
    const char* origin;      /* Optional label, may be NULL */
} rme_gpt_mapping_t;

/* One diagnostic issue. Strings are NUL-terminated and owned by the report. */
typedef struct rme_gpt_issue {
    int code;                /* rme_gpt_code_t */
    int severity;             /* rme_gpt_severity_t */
    uint64_t address;
    uint64_t end;
    int pas_a;               /* rme_gpt_pas_t, valid when has_pas_pair */
    int pas_b;
    int has_pas_pair;
    char where_a[128];
    char where_b[128];
    char message[256];
} rme_gpt_issue_t;

typedef struct rme_gpt_report {
    int ok;                  /* 1 iff no Error-severity issues */
    size_t issue_count;
    rme_gpt_issue_t* issues; /* Array of issue_count; free with
                                rme_gpt_report_free() */
} rme_gpt_report_t;

typedef struct rme_gpt_verifier rme_gpt_verifier_t;

/*
 * Create a verifier bound to a GPT geometry.
 * granule_bytes      : 4096, 16384 or 65536
 * l0_region_bytes    : 1 GiB, 16 GiB, 64 GiB or 512 GiB
 * protected_bytes    : PPS span (must be >= l0_region_bytes)
 * Returns NULL on invalid geometry or allocation failure.
 */
rme_gpt_verifier_t* rme_gpt_verifier_create(uint64_t granule_bytes,
                                             uint64_t l0_region_bytes,
                                             uint64_t protected_bytes);

void rme_gpt_verifier_destroy(rme_gpt_verifier_t* verifier);

/*
 * Verify an array of candidate mappings using the RME-safe default policy.
 * The caller owns *report and must release it with rme_gpt_report_free().
 * Returns RME_GPT_STATUS_OK when the verification ran; inspect report->ok
 * for the security verdict. Negative return codes indicate ABI misuse.
 */
rme_gpt_status_t rme_gpt_verify_mappings(const rme_gpt_verifier_t* verifier,
                                         const rme_gpt_mapping_t* mappings,
                                         size_t count,
                                         rme_gpt_report_t* report);

void rme_gpt_report_free(rme_gpt_report_t* report);

/* Stable name helpers (return static strings). */
const char* rme_gpt_code_name(int code);
const char* rme_gpt_pas_name(int pas);
int rme_gpt_gpi_encoding(int pas);
const char* rme_gpt_version_string(void);

#ifdef __cplusplus
}
#endif

#endif /* RME_GPT_RME_GPT_C_H */
