// Package registry implements an embeddable OCI Distribution v1.1 metadata
// index, Referrers query layer, cross-repository blob mount accounting, and
// online tri-color mark-and-sweep garbage collection.
//
// The package uses only the Go standard library. Registry is safe for
// concurrent use. Content is addressed by SHA-256 digests; repository tags,
// index edges, manifest references, subject reverse edges, upload sessions,
// and grace windows are coordinated by a single read/write metadata lock
// plus a GC revision barrier.
package registry
