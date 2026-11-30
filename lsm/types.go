// Package lsm implements the compaction core of a leveled LSM-tree key-value
// store (RocksDB/Pebble style): version metadata and compaction picking,
// range-tombstone fragmentation, snapshot-aware merge compaction, and
// read-path verification helpers. It has zero external dependencies.
package lsm

// Kind is the type of a point record.
type Kind uint8

const (
	// KindValue is a regular key-value pair.
	KindValue Kind = iota
	// KindDelete is a point deletion tombstone.
	KindDelete
)

// PointRecord is a single versioned point operation on a user key.
type PointRecord struct {
	Key   string
	Seq   uint64
	Kind  Kind
	Value []byte
}

// RangeTombstone deletes all point keys in [Start, End) whose sequence
// number is strictly smaller than Seq.
type RangeTombstone struct {
	Start string
	End   string
	Seq   uint64
}
