// Minimal extern "C" embedding surface for mount approvers written in C or
// other languages. The C++ API in btrfs_guard.hpp is the primary interface.
#ifndef BTRFS_GUARD_C_API_H
#define BTRFS_GUARD_C_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct btrfs_guard_finding {
    const char* code;
    const char* stage;
    const char* message;
    uint64_t offset;
} btrfs_guard_finding;

typedef struct btrfs_guard_report {
    int accepted;                 // 1 = safe to mount, 0 = rejected
    uint64_t image_bytes;
    uint32_t sectorsize;
    uint32_t nodesize;
    uint16_t csum_type;
    size_t finding_count;
    const btrfs_guard_finding* findings; // owned by the report handle
} btrfs_guard_report;

// Verifies the image at path. Returns 0 on success (inspect out->accepted),
// -1 on I/O or usage failure (out is zeroed). Free with
// btrfs_guard_report_free().
int btrfs_guard_verify_file(const char* path, btrfs_guard_report* out);

void btrfs_guard_report_free(btrfs_guard_report* report);

#ifdef __cplusplus
}
#endif

#endif // BTRFS_GUARD_C_API_H
