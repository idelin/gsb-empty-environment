// Package xdsclient is a zero-dependency client-side subscription manager for
// the four xDS resource types (LDS, RDS, CDS, EDS) over both the
// State-of-the-World (SotW) and Delta xDS transport protocols.
//
// The package models the responsibilities of an Envoy-like data-plane proxy
// configuration layer without depending on gRPC, protobuf or any other third
// party module:
//
//   - Subscription bookkeeping per resource type: the explicit subscription
//     set, whether the stream is a wildcard ("") subscription, and the latest
//     version_info/response_nonce pair.
//   - SotW vs Delta lifecycle differences: omitted resources mean deletion in
//     SotW (for wildcard streams, or for subscribed names on explicit streams),
//     while Delta only deletes resources listed in removed_resources.
//   - A strict warming state machine: a new Listener cannot replace the active
//     one until every referenced RDS route (and every cluster referenced by
//     those routes) is active; a new Cluster cannot activate until its EDS
//     endpoints are active. The previous active version keeps serving while a
//     newer version sits in the warming slot, and the switch is atomic once
//     all dependencies are satisfied.
//   - Validation with protocol-correct ACK/NACK generation: a NACK always
//     carries the latest response_nonce but falls back to the last successfully
//     ACKed version_info, so the control plane cannot drift into a re-push loop.
//   - Per-resource TTL handling: expired resources are evicted automatically,
//     and a heartbeat carrying the same version only refreshes the TTL timer
//     without re-running validation or churning the warming state.
//   - Delta reconnect support via initial_resource_versions so the server only
//     has to stream the diff plus deletions.
package xdsclient
