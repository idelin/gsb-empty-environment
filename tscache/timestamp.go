// Package tscache implements a zero-dependency, byte-order interval
// timestamp cache used to enforce serializable snapshot isolation inside a
// single replication range.
//
// The cache records, for every byte-key interval that a transaction has
// read, the largest read timestamp and the set of transaction IDs that
// observed that timestamp. A later write at timestamp writeTs must bump its
// commit timestamp whenever it would overwrite a key whose cached read
// timestamp is >= writeTs and belongs to a different transaction.
package tscache

import "strconv"

// Timestamp is a minimal hybrid logical clock (HLC) timestamp: a physical
// wall-time component ordered first, followed by a logical counter.
//
// The zero value is the empty timestamp and sorts before every real
// timestamp.
type Timestamp struct {
	Wall    int64
	Logical int32
}

// IsEmpty reports whether t is the zero timestamp.
func (t Timestamp) IsEmpty() bool {
	return t.Wall == 0 && t.Logical == 0
}

// Less reports whether t strictly precedes o in timestamp order.
func (t Timestamp) Less(o Timestamp) bool {
	if t.Wall != o.Wall {
		return t.Wall < o.Wall
	}
	return t.Logical < o.Logical
}

// Equal reports whether t and o are the same timestamp.
func (t Timestamp) Equal(o Timestamp) bool {
	return t.Wall == o.Wall && t.Logical == o.Logical
}

// Next returns the smallest timestamp strictly greater than t. It is used
// to compute the "read timestamp + 1" write-too-old bump.
func (t Timestamp) Next() Timestamp {
	return Timestamp{Wall: t.Wall, Logical: t.Logical + 1}
}

// String renders the timestamp as "wall.logical" (or "<empty>").
func (t Timestamp) String() string {
	if t.IsEmpty() {
		return "<empty>"
	}
	return strconv.FormatInt(t.Wall, 10) + "." + strconv.FormatInt(int64(t.Logical), 10)
}
