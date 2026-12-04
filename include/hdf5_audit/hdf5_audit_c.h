/*
 * hdf5_audit_c.h - stable C ABI for the HDF5 static audit library.
 *
 * The admission service (any language with FFI) can call
 * hdf5_audit_scan_file() and receive a NUL-terminated JSON report allocated
 * with malloc(); release it with hdf5_audit_free().
 */

#ifndef HDF5_AUDIT_C_H
#define HDF5_AUDIT_C_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns a malloc'd UTF-8 JSON string, or NULL on allocation failure.
 * Never throws; file errors are encoded as an IoError finding in the JSON. */
char* hdf5_audit_scan_file(const char* path);

/* Returns 1 when the report accepts the file (no Error/Critical finding),
 * 0 when rejected, and -1 on invalid arguments. */
int hdf5_audit_accepted_file(const char* path);

/* Frees a string returned by hdf5_audit_scan_file. */
void hdf5_audit_free(void* pointer);

/* Library version string, e.g. "1.0.0". */
const char* hdf5_audit_version(void);

#ifdef __cplusplus
}
#endif

#endif /* HDF5_AUDIT_C_H */
