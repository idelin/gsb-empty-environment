package dnsupdate

import (
	"bytes"
	"strings"
	"sync"
)

// zoneData is the mutable content of a zone. It is only ever accessed while
// the owning Zone lock is held; a deep copy is used for transaction
// snapshots so that a failed UPDATE leaves zero state behind.
type zoneData struct {
	origin string
	class  uint16
	// names maps a canonical owner name to its RRsets keyed by type.
	names map[string]map[uint16][]RR
}

// Zone is an in-memory authoritative zone supporting serialized RFC 2136
// dynamic updates. The zero value is not usable; create zones with NewZone.
type Zone struct {
	mu      sync.RWMutex
	data    *zoneData
	history []IXFR
	maxHist int
}

// NewZone creates a zone whose apex is defined by soa. The zone must contain
// at least one NS record at its apex. rrs may carry additional initial
// records (the SOA and apex NS records are included in rrs as well).
func NewZone(soa RR, rrs []RR) (*Zone, error) {
	if soa.Type != TypeSOA || len(soa.RData) == 0 {
		return nil, ErrWire
	}
	if _, err := ParseSOA(soa.RData); err != nil {
		return nil, err
	}
	origin := canonicalName(soa.Name)
	d := &zoneData{
		origin: origin,
		class:  soa.Class,
		names:  map[string]map[uint16][]RR{},
	}
	d.put(soa)
	hasNS := false
	for _, rr := range rrs {
		rr.Name = canonicalName(rr.Name)
		// Initial content is limited to in-zone names.
		if !d.inZone(rr.Name) {
			return nil, ErrWire
		}
		d.put(rr)
		if rr.Name == origin && rr.Type == TypeNS {
			hasNS = true
		}
	}
	if !hasNS {
		return nil, ErrWire
	}
	return &Zone{data: d, maxHist: 100}, nil
}

// Origin returns the canonical zone apex name.
func (z *Zone) Origin() string {
	z.mu.RLock()
	defer z.mu.RUnlock()
	return z.data.origin
}

// Class returns the zone class.
func (z *Zone) Class() uint16 {
	z.mu.RLock()
	defer z.mu.RUnlock()
	return z.data.class
}

func (d *zoneData) put(rr RR) {
	rr.Name = canonicalName(rr.Name)
	sets, ok := d.names[rr.Name]
	if !ok {
		sets = map[uint16][]RR{}
		d.names[rr.Name] = sets
	}
	sets[rr.Type] = append(sets[rr.Type], rr)
}

// inZone reports whether name is within the zone (the apex itself included).
func (d *zoneData) inZone(name string) bool {
	name = canonicalName(name)
	if name == d.origin {
		return true
	}
	// A sub-domain name ends with the origin labels preceded by a label
	// separator; the origin itself was handled above.
	return d.origin == "." || strings.HasSuffix(name, "."+d.origin)
}

// clone returns a deep copy usable as an all-or-nothing transaction working
// set.
func (d *zoneData) clone() *zoneData {
	c := &zoneData{origin: d.origin, class: d.class, names: make(map[string]map[uint16][]RR, len(d.names))}
	for name, sets := range d.names {
		cs := make(map[uint16][]RR, len(sets))
		for rtype, rrs := range sets {
			cp := make([]RR, len(rrs))
			for i, rr := range rrs {
				cp[i] = RR{
					Name:  rr.Name,
					Type:  rr.Type,
					Class: rr.Class,
					TTL:   rr.TTL,
					RData: append([]byte(nil), rr.RData...),
				}
			}
			cs[rtype] = cp
		}
		c.names[name] = cs
	}
	return c
}

// lookupRRset returns the RRset at name/rtype, or nil.
func (d *zoneData) lookupRRset(name string, rtype uint16) []RR {
	if sets, ok := d.names[canonicalName(name)]; ok {
		return sets[rtype]
	}
	return nil
}

// nameExists reports whether any RR of any type is owned by name.
func (d *zoneData) nameExists(name string) bool {
	sets, ok := d.names[canonicalName(name)]
	return ok && len(sets) > 0
}

// soa returns the apex SOA record.
func (d *zoneData) soa() RR {
	return d.lookupRRset(d.origin, TypeSOA)[0]
}

// apexNSCount returns the number of NS records at the zone apex.
func (d *zoneData) apexNSCount() int {
	return len(d.lookupRRset(d.origin, TypeNS))
}

// rrEqual reports RDATA equality between two records (case-insensitive name
// comparison happens through canonicalization; RDATA bytes are canonical).
// Class is deliberately excluded: section 3.4.3.3 deletes use CLASS=NONE
// against records stored with the zone class.
func rrEqual(a, b RR) bool {
	return a.Name == b.Name && a.Type == b.Type && bytes.Equal(a.RData, b.RData)
}

// LookupRRset returns a snapshot copy of the RRset at name/rtype.
func (z *Zone) LookupRRset(name string, rtype uint16) []RR {
	z.mu.RLock()
	defer z.mu.RUnlock()
	rrs := z.data.lookupRRset(name, rtype)
	if rrs == nil {
		return nil
	}
	out := make([]RR, len(rrs))
	for i, rr := range rrs {
		out[i] = rr
		out[i].RData = append([]byte(nil), rr.RData...)
	}
	return out
}

// NameExists reports whether the zone owns any record at name.
func (z *Zone) NameExists(name string) bool {
	z.mu.RLock()
	defer z.mu.RUnlock()
	return z.data.nameExists(name)
}

// SOA returns a copy of the apex SOA record.
func (z *Zone) SOA() RR {
	z.mu.RLock()
	defer z.mu.RUnlock()
	rr := z.data.soa()
	rr.RData = append([]byte(nil), rr.RData...)
	return rr
}

// Snapshot returns a point-in-time deep copy of every RR in the zone.
func (z *Zone) Snapshot() []RR {
	z.mu.RLock()
	defer z.mu.RUnlock()
	var out []RR
	for _, sets := range z.data.names {
		for _, rrs := range sets {
			for _, rr := range rrs {
				cp := rr
				cp.RData = append([]byte(nil), rr.RData...)
				out = append(out, cp)
			}
		}
	}
	return out
}
