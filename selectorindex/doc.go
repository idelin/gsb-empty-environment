// Package selectorindex implements a standard-library-only selector parser
// and bidirectional inverted-index matching engine for embedded control-plane
// cache layers.
//
// The package provides:
//
//   - Kubernetes-compatible LabelSelector parsing for "=", "==", "!=",
//     "in", "notin", bare existence, and "!key" requirements.
//   - Validation of DNS-subdomain-qualified label keys and label values,
//     plus static detection of impossible conjunctions.
//   - Dotted-path FieldSelector parsing and evaluation over flat maps,
//     nested maps, or typed structs.
//   - A forward object index for selector-to-object retrieval.
//   - A reverse subscription index and maintained match relation for
//     object-to-watcher incremental routing.
//
// Engine methods are safe for concurrent use. Mutation methods update all
// indexes atomically under a write lock and dispatch event handlers after
// releasing the lock.
package selectorindex
