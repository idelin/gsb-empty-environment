// Package zab implements the synchronization adjudication and ordered
// Broadcast state machine used by a ZooKeeper-style metadata coordination
// kernel. It depends only on the Go standard library.
//
// # ZXID encoding
//
// A ZXID is a uint64 with a uint32 epoch in the high bits and a uint32
// epoch-local counter in the low bits. New leader epochs are represented by
// NewZXID(epoch, 0); transaction counters start at one and are strictly
// ordered across epoch boundaries.
//
// # Discovery
//
// Use Discovery or DiscoverNewEpoch to collect CEPOCH/ACKEPOCH reports from a
// quorum. Complete returns NewEpoch = NewZXID(maxOldEpoch+1, 0), which is
// strictly greater than every reported old epoch and has a zero counter.
//
// # Synchronization
//
// Build a LeaderHistory from the prospective leader's committed log and use
// SyncPlanner.Plan with each PeerState. The returned SyncPlan is an ordered
// sequence of DIFF, TRUNC, and SNAP instructions. SyncPlan.Apply executes the
// sequence against a follower Log. Same-ZXID/payload conflicts and attempts
// to truncate committed prefixes return safety errors.
//
// # Broadcast
//
// LeaderBroadcast.Propose assigns the next ZXID and returns a PROPOSAL.
// Followers use FollowerBroadcast.HandleProposal to persist and return ACKs.
// LeaderBroadcast.HandleAck counts distinct acknowledgements and returns
// ordered COMMIT messages once the contiguous prefix reaches the quorum.
// FollowerBroadcast.HandleCommit applies the commit boundary. Messages from
// an older epoch are rejected before touching a follower log.
//
// The package is intentionally transport-independent: callers can deliver the
// returned typed messages over TCP, channels, or an in-process simulator.
package zab
