package mvcc

// EventType is the kind of a watch event.
type EventType int

const (
	// PUT is emitted when a key is created or updated.
	PUT EventType = iota
	// DELETE is emitted when a key is deleted.
	DELETE
)

func (t EventType) String() string {
	if t == DELETE {
		return "DELETE"
	}
	return "PUT"
}

// KeyValue is a versioned key/value pair with MVCC metadata.
type KeyValue struct {
	Key            []byte
	Value          []byte
	CreateRevision int64
	ModRevision    int64
	Version        int64
	Lease          int64
}

// Event is a single state transition of a key.
type Event struct {
	Type EventType
	// Kv holds the new state. For DELETE events only Key and ModRevision
	// are populated.
	Kv *KeyValue
	// PrevKv holds the state overwritten by this event. It is delivered
	// only to watchers created with WithPrevKV.
	PrevKv *KeyValue
}
