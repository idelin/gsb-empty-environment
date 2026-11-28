package rtr

import (
	"net/netip"
	"sort"

	"prescreen.local/ps-8c44743dd3/aspa"
	"prescreen.local/ps-8c44743dd3/rov"
)

// PrefixRecord is one announced prefix/ASN/maxLength tuple from an RTR cache.
type PrefixRecord struct {
	Prefix    netip.Prefix
	MaxLength uint8
	ASN       uint32
}

// ASPARecord is one customer ASN and its authorized provider set.  An empty
// Providers slice is an explicit negative attestation, not missing data.
type ASPARecord struct {
	Customer  uint32
	Providers []uint32
}

type prefixKey struct {
	prefix    netip.Prefix
	maxLength uint8
	asn       uint32
}

// Snapshot is an immutable view of a fully synchronized RTR cache.  A
// snapshot is only published after End of Data, so readers never observe a
// partially applied transaction.
type Snapshot struct {
	SessionID uint16
	Serial    uint32
	Valid     bool

	prefixes map[prefixKey]PrefixRecord
	aspas    map[uint32]ASPARecord
}

func newSnapshot(sessionID uint16) *Snapshot {
	return &Snapshot{
		SessionID: sessionID,
		prefixes:  make(map[prefixKey]PrefixRecord),
		aspas:     make(map[uint32]ASPARecord),
	}
}

func (s *Snapshot) clone() *Snapshot {
	out := &Snapshot{
		SessionID: s.SessionID,
		Serial:    s.Serial,
		Valid:     s.Valid,
		prefixes:  make(map[prefixKey]PrefixRecord, len(s.prefixes)),
		aspas:     make(map[uint32]ASPARecord, len(s.aspas)),
	}
	for k, v := range s.prefixes {
		out.prefixes[k] = v
	}
	for k, v := range s.aspas {
		providers := append([]uint32(nil), v.Providers...)
		out.aspas[k] = ASPARecord{Customer: v.Customer, Providers: providers}
	}
	return out
}

// Prefixes returns a sorted copy of all prefix records.
func (s *Snapshot) Prefixes() []PrefixRecord {
	if s == nil {
		return nil
	}
	out := make([]PrefixRecord, 0, len(s.prefixes))
	for _, record := range s.prefixes {
		out = append(out, record)
	}
	sort.Slice(out, func(i, j int) bool {
		return prefixLess(out[i], out[j])
	})
	return out
}

// PrefixRecords is an alias for Prefixes.
func (s *Snapshot) PrefixRecords() []PrefixRecord { return s.Prefixes() }

// ASPAs returns a sorted copy of all ASPA records.
func (s *Snapshot) ASPAs() []ASPARecord {
	if s == nil {
		return nil
	}
	out := make([]ASPARecord, 0, len(s.aspas))
	for _, record := range s.aspas {
		providers := append([]uint32(nil), record.Providers...)
		out = append(out, ASPARecord{Customer: record.Customer, Providers: providers})
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Customer < out[j].Customer })
	return out
}

// ASPARecords is an alias for ASPAs.
func (s *Snapshot) ASPARecords() []ASPARecord { return s.ASPAs() }

// Len returns the combined number of prefix and ASPA records.
func (s *Snapshot) Len() int {
	if s == nil {
		return 0
	}
	return len(s.prefixes) + len(s.aspas)
}

// LookupPrefix returns an exact prefix record.
func (s *Snapshot) LookupPrefix(prefix netip.Prefix, maxLength uint8, asn uint32) (PrefixRecord, bool) {
	if s == nil {
		return PrefixRecord{}, false
	}
	if maxLength == 0 && prefix.Bits() > 0 {
		maxLength = uint8(prefix.Bits())
	}
	key := prefixKey{prefix: prefix.Masked(), maxLength: maxLength, asn: asn}
	record, ok := s.prefixes[key]
	return record, ok
}

// LookupASPA returns the ASPA record for customer.
func (s *Snapshot) LookupASPA(customer uint32) (ASPARecord, bool) {
	if s == nil {
		return ASPARecord{}, false
	}
	record, ok := s.aspas[customer]
	if !ok {
		return ASPARecord{}, false
	}
	return ASPARecord{
		Customer:  record.Customer,
		Providers: append([]uint32(nil), record.Providers...),
	}, true
}

// ROVTable builds an independent ROA table from the snapshot.  The caller may
// mutate the returned table without affecting the snapshot.
func (s *Snapshot) ROVTable() *rov.Table {
	table := rov.NewTable()
	if s == nil {
		return table
	}
	for _, record := range s.prefixes {
		_ = table.Add(rov.ROA{
			Prefix:    record.Prefix,
			MaxLength: record.MaxLength,
			ASN:       record.ASN,
		})
	}
	return table
}

// ASPATable builds an independent ASPA provider table from the snapshot.
func (s *Snapshot) ASPATable() *aspa.Table {
	table := aspa.NewTable()
	if s == nil {
		return table
	}
	for _, record := range s.aspas {
		_ = table.Add(record.Customer, record.Providers...)
	}
	return table
}

func prefixLess(a, b PrefixRecord) bool {
	if cmp := a.Prefix.Addr().Compare(b.Prefix.Addr()); cmp != 0 {
		return cmp < 0
	}
	if a.Prefix.Bits() != b.Prefix.Bits() {
		return a.Prefix.Bits() < b.Prefix.Bits()
	}
	if a.MaxLength != b.MaxLength {
		return a.MaxLength < b.MaxLength
	}
	return a.ASN < b.ASN
}
