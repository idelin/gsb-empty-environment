// Package bookkeeper implements the placement, acknowledgement, fencing, and
// recovery state machines of an Apache BookKeeper-style distributed log.
//
// A ledger is an ordered sequence of entries. Its placement history is a list
// of fragments; each fragment names an ensemble of E Bookies. Entry id i is
// written to Qw consecutive Bookies starting at (i % E) inside the fragment
// that owns i. A write is acknowledged after Qa distinct replicas confirm it,
// and the writer's Last Add Confirmed (LAC) advances only across an unbroken
// confirmed prefix.
//
// When a Bookie write fails, the Writer changes the ensemble at LAC+1, replaces
// the failed Bookie with a healthy spare, and replays every in-flight entry
// with its original id. Entries at or below LAC are never remapped.
//
// A reader taking over an open ledger first fences the latest ensemble. Fencing
// succeeds only after E-Qw+1 Bookies acknowledge the FENCE, which guarantees
// that every possible Qw write set intersects a fenced Bookie. The reader then
// scans forward from the maximum observed LAC, fills every readable entry to a
// full Qw write quorum, and stops at the first id for which E-Qw+1 Bookies
// answer NoSuchEntry. The ledger is closed at that precise truncation point.
//
// The package has no dependencies outside the Go standard library.
package bookkeeper
