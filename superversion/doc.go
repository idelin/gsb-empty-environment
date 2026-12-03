// Package superversion implements immutable SuperVersion reference tracking
// and safe garbage collection for a storage version layer.
//
// The package models an LSM-style version chain: every committed merge or
// flush produces an incremental VersionEdit, which is durably appended to a
// manifest log and atomically swaps the global SuperVersion. Old
// SuperVersions become obsolete but are only destroyed once every long-lived
// iterator or checkpoint snapshot has released its reference, so SST files
// that are still pinned can never be physically unlinked.
//
// Files whose reference count reaches zero are handed to a rate-limited
// scavenger that reclaims them in byte-sized chunks instead of performing a
// single full-size synchronous truncation. The scavenger supports an
// emergency mode (manual or driven by a disk-watermark callback) that
// bypasses the byte quota.
//
// On startup the manifest edit stream is replayed and a full directory scan
// identifies orphan SST files: numbers that never reached a committed edit.
// Preallocated numbers of in-progress writes are tracked in memory and are
// never treated as orphans while the process is alive; after a crash they
// are, by definition, ghost files and are reclaimed on restart.
//
// Only the Go standard library is used.
package superversion
