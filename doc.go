// Package rangelease implements an in-memory, dependency-free model of the
// range, lease, split/merge, and closed-timestamp follower-read invariants used
// by distributed NewSQL storage layers.
//
// The engine owns one ordered range table covering [MinKey, MaxKey). All lease
// changes and MVCC mutations are serialized, so a transfer is a fenced point in
// logical time: writes before it are committed and writes after it must use the
// new leaseholder.
//
// Lease intervals are half-open. Replicas other than the current holder may
// begin a lease only at or after the previous Expiration. Expiration-based and
// epoch-based leases are both represented by Lease.
//
// Split copies the source range's lease, MVCC history partition, closed
// timestamp, replica set, and follower progress to the right range. Merge
// requires adjacent key boundaries and identical replica sets, and takes the
// minimum closed timestamp.
//
// A write at or below ClosedTS is advanced to ClosedTS+1 by default or rejected
// in strict mode. A follower read above the replica's local closed/applied
// position returns ErrRedirectToLeaseholder.
package rangelease
