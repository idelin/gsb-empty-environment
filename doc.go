// Package gcplan implements exact deduplication-aware garbage-collection
// planning for content-addressed backup containers.
//
// A GC round receives fixed-capacity physical containers, the union of live
// fingerprints referenced by surviving snapshots, and a single rewrite I/O
// byte budget B. Solve enumerates every subset of the (at most
// MaxContainers) old containers. For each subset it computes the distinct
// live fingerprints that still have to be written: fingerprints duplicated
// inside the selected subset are written once, and fingerprints already held
// by an unselected retained container are not written at all. An exact
// bin-packing search then gives the minimum number of new containers needed.
//
// The returned plan maximizes the net number of released physical containers
// (len(selected old containers) - len(new containers)) subject to write bytes
// <= B. Ties are broken by smaller total write bytes and then by the
// lexicographically smallest zero-based selected-index vector. When no
// subset yields a positive net release, the empty subset wins and Solve
// returns an empty plan.
package gcplan
