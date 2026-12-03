// Package llbsolver implements a BuildKit LLB style content-addressed DAG
// scheduler with a two-level cache resolver.
//
// The package is built only with the Go standard library and provides four
// cooperating pieces:
//
//   - Topological compilation of an Op graph into a Vertex graph. Compilation
//     detects circular dependencies and merges ops whose recursive content
//     digest is identical, so a shared sub-graph is executed at most once.
//   - A two-stage cache model. Every vertex owns a recursive fast digest that
//     is derived from its own instruction and the fast digests of all inputs.
//     A fast-digest hit resolves immediately; a miss can fall through to an
//     asynchronous slow content checksum (for example a checksum of a source
//     directory filtered by a mask). A slow hit warms the fast entry and lets
//     every already-solved downstream vertex be skipped as well.
//   - Reference-counted cancellation built around independent waiters. Each
//     resolver is an isolated waiter on a shared vertex run; cancelling one
//     waiter only withdraws that reference and the underlying work is
//     cancelled solely after the last waiter disappears.
//   - Exact cache provenance. Every Result carries the ordered sequence of
//     CacheKey records covering the vertex and the complete input chain.
package llbsolver
