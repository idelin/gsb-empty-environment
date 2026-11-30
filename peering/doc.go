// Package peering implements the placement-group peering decision state
// machine used after a topology change: given the current epoch, the up and
// acting sets, min_size, the ordered past-interval history and the pg_info and
// logs reported by reachable OSDs, it decides whether the PG may activate and,
// if so, which OSD holds the authoritative log and exactly how every other
// acting replica must be repaired.
//
// # Safety rule
//
// A write is acknowledged only after min_size replicas of the acting set in
// force at that time applied it. If some past interval that could have gone rw
// has no reachable acting member left, an acknowledged write from that
// interval may exist only on lost OSDs. Peering cannot prove that nothing was
// lost, so Run returns StateIncomplete and the PG must not activate.
// Otherwise peering must keep the log far enough back to cover every version a
// reachable member of a maybe-went-rw interval might hold; that version is the
// "floor" the authoritative log must reach.
//
// # Authority selection
//
// Among acting OSDs whose log reaches the floor and which reproduce every
// provably committed version identically, Run picks the newest last_update
// (then the newest last_epoch_started, the longest retained log and finally
// the lowest OSD id). A version is provably committed when at least min_size
// reachable OSDs reported the same effect at it. A candidate covers such a
// version when it carries it in its log or when the version already sits
// inside its last_complete prefix, which is why covering every provably
// committed version also covers every commit made after last_epoch_started.
//
// # Repair
//
// Each remaining acting replica is compared with the authority from newest
// version down. Entries strictly above the divergence point that the authority
// does not hold identically are reported as Divergent and rolled back to the
// prior version recorded in the log; authoritative versions the replica lacks
// (or holds differently) are reported per object in Missing. If the
// authority's log_tail is already newer than the replica's last_update, the gap
// cannot be replayed and the replica is marked ModeBackfill instead.
package peering
