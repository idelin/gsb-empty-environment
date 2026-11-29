package ospfv3

import (
	"cmp"
	"slices"
)

// InstallStatus describes the outcome of an LSDB insertion.
type InstallStatus uint8

const (
	// InstallNew means the LSA was not previously present.
	InstallNew InstallStatus = iota
	// InstallUpdated means a more recent instance replaced the stored one.
	InstallUpdated
	// InstallUnchanged means the two instances compare as the same.
	InstallUnchanged
	// InstallRejected means the stored instance is more recent.
	InstallRejected
)

func (s InstallStatus) String() string {
	switch s {
	case InstallNew:
		return "new"
	case InstallUpdated:
		return "updated"
	case InstallUnchanged:
		return "unchanged"
	case InstallRejected:
		return "rejected"
	default:
		return "unknown"
	}
}

// LSDB is an in-memory OSPFv3 area link state database.  It is safe for
// sequential control-plane use; it is not internally synchronized.
type LSDB struct {
	entries map[LSAKey]*LSA
}

// NewLSDB returns an empty link state database.
func NewLSDB() *LSDB {
	return &LSDB{entries: make(map[LSAKey]*LSA)}
}

// Insert installs an LSA using the RFC 2328 section 13.1 recency ordering.
// The stored LSA is a deep copy, so callers may reuse the input.  Structural
// errors and the reserved sequence number are rejected.  Checksum validity is
// not enforced here; use ChecksumValid on the LSA if required.
func (db *LSDB) Insert(l *LSA) (InstallStatus, error) {
	if db == nil {
		return InstallRejected, ErrNilLSDB
	}
	if l == nil {
		return InstallRejected, ErrNilLSA
	}
	incoming := l.Clone()
	if incoming.Age > MaxAge {
		incoming.Age = MaxAge
	}
	if err := incoming.Validate(); err != nil {
		return InstallRejected, err
	}
	incoming.Length = uint16(lsaHeaderLen + len(incoming.Body))

	key := incoming.Key()
	existing, ok := db.entries[key]
	if !ok {
		db.entries[key] = incoming
		return InstallNew, nil
	}
	switch recency := CompareLSA(incoming, existing); {
	case recency > 0:
		db.entries[key] = incoming
		return InstallUpdated, nil
	case recency == 0:
		return InstallUnchanged, nil
	default:
		return InstallRejected, nil
	}
}

// Get returns a copy of the LSA with the given key.
func (db *LSDB) Get(key LSAKey) (*LSA, bool) {
	l, ok := db.get(key)
	if !ok {
		return nil, false
	}
	return l.Clone(), true
}

func (db *LSDB) get(key LSAKey) (*LSA, bool) {
	if db == nil {
		return nil, false
	}
	l, ok := db.entries[key]
	return l, ok
}

// Lookup is a convenience wrapper around Get.
func (db *LSDB) Lookup(typ uint16, linkStateID uint32, advertisingRouter RouterID) (*LSA, bool) {
	return db.Get(LSAKey{Type: typ, LinkStateID: linkStateID, AdvertisingRouter: advertisingRouter})
}

// RouterLSAs returns copies of every Router-LSA fragment advertised by
// router, in Link State ID order.
func (db *LSDB) RouterLSAs(router RouterID) []*LSA {
	if db == nil {
		return nil
	}
	var out []*LSA
	for _, key := range db.Keys() {
		if key.Type != LSATypeRouter || key.AdvertisingRouter != router {
			continue
		}
		if l, ok := db.get(key); ok {
			out = append(out, l.Clone())
		}
	}
	return out
}

func (db *LSDB) hasUsableRouterLSA(router RouterID) bool {
	if db == nil {
		return false
	}
	for key, l := range db.entries {
		if key.Type == LSATypeRouter && key.AdvertisingRouter == router && l.Age < MaxAge {
			return true
		}
	}
	return false
}

// Remove deletes an LSA immediately.
func (db *LSDB) Remove(key LSAKey) bool {
	if db == nil {
		return false
	}
	if _, ok := db.entries[key]; !ok {
		return false
	}
	delete(db.entries, key)
	return true
}

// Len returns the number of LSAs in the database.
func (db *LSDB) Len() int {
	if db == nil {
		return 0
	}
	return len(db.entries)
}

// Keys returns the LSDB keys in deterministic order.
func (db *LSDB) Keys() []LSAKey {
	if db == nil {
		return nil
	}
	keys := make([]LSAKey, 0, len(db.entries))
	for key := range db.entries {
		keys = append(keys, key)
	}
	slices.SortFunc(keys, compareLSAKey)
	return keys
}

// All returns copies of every LSA in deterministic order.
func (db *LSDB) All() []*LSA {
	if db == nil {
		return nil
	}
	keys := db.Keys()
	lsas := make([]*LSA, 0, len(keys))
	for _, key := range keys {
		lsas = append(lsas, db.entries[key].Clone())
	}
	return lsas
}

// SetMaxAge prematurely ages an LSA to MaxAge.  The LSA remains in the LSDB
// until PurgeMaxAge is called, mirroring the flooding state of a flushed LSA.
func (db *LSDB) SetMaxAge(key LSAKey) bool {
	l, ok := db.get(key)
	if !ok {
		return false
	}
	l.Age = MaxAge
	return true
}

// Age adds elapsed seconds to every LSA's age and removes LSAs that reach
// MaxAge.  It returns the keys that were flushed.  Use AdvanceAge when
// MaxAge entries must be retained for flooding.
func (db *LSDB) Age(elapsed uint16) []LSAKey {
	return db.age(elapsed, true)
}

// AdvanceAge is like Age but leaves LSAs at MaxAge in the database.  They
// remain excluded from SPF and can be removed later with PurgeMaxAge.
func (db *LSDB) AdvanceAge(elapsed uint16) []LSAKey {
	return db.age(elapsed, false)
}

func (db *LSDB) age(elapsed uint16, purge bool) []LSAKey {
	if db == nil {
		return nil
	}
	var expired []LSAKey
	for key, l := range db.entries {
		if l.Age >= MaxAge {
			if purge {
				delete(db.entries, key)
				expired = append(expired, key)
			}
			continue
		}
		age := uint32(l.Age) + uint32(elapsed)
		if age >= MaxAge {
			l.Age = MaxAge
			expired = append(expired, key)
			if purge {
				delete(db.entries, key)
			}
		} else {
			l.Age = uint16(age)
		}
	}
	slices.SortFunc(expired, compareLSAKey)
	return expired
}

// PurgeMaxAge removes every LSA that has reached MaxAge and returns their
// keys.
func (db *LSDB) PurgeMaxAge() []LSAKey {
	if db == nil {
		return nil
	}
	var purged []LSAKey
	for key, l := range db.entries {
		if l.Age >= MaxAge {
			delete(db.entries, key)
			purged = append(purged, key)
		}
	}
	slices.SortFunc(purged, compareLSAKey)
	return purged
}

// AgeAndPurge is an alias for Age, kept for callers that prefer to make the
// purge explicit.
func (db *LSDB) AgeAndPurge(elapsed uint16) []LSAKey {
	return db.Age(elapsed)
}

func compareLSAKey(a, b LSAKey) int {
	if c := cmp.Compare(a.Type, b.Type); c != 0 {
		return c
	}
	if c := cmp.Compare(a.LinkStateID, b.LinkStateID); c != 0 {
		return c
	}
	return cmp.Compare(uint32(a.AdvertisingRouter), uint32(b.AdvertisingRouter))
}
