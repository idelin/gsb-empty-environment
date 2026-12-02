// Package raidz implements a ZFS-style variable-width RAID-Z mapping and
// reconstruction layer for block virtual devices.
//
// A configuration is described by the physical disk count W, parity level
// P in {1, 2, 3}, and the sector size. A logical block of L sectors is split
// into rows containing at most W-P data sectors. Every row has P independent
// GF(256) Vandermonde parity sectors, and the first parity disk rotates with
// the block start offset and row index.
//
// Tail Skip sectors are alignment padding only. They are included in the
// physical column map but are never encoded as data or parity and are ignored
// by reconstruction. Rebuilding accepts at most P distinct offline disks; more
// than P failures returns ErrTooManyFailures.
package raidz
