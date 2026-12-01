// Package xdsdelta implements a zero-dependency, importable xDS Delta
// (incremental discovery) configuration orchestration and distribution core.
//
// It models CDS, EDS, LDS and RDS resources, wildcard and explicit
// subscriptions, a global versioned dependency graph, Reference Integrity
// fences, per-connection nonce queues, per-resource ACKed versions, and
// bounded NACK retry backoff. The package uses only the Go standard library.
package xdsdelta
