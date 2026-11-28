package rtr

import (
	"fmt"
	"net/netip"
	"sort"
	"sync"
)

// Synchronizer applies an RTR v1 cache response transactionally.  Payload
// PDUs are accumulated in a private double buffer and become visible only when
// End of Data for the same session is received.
//
// A session ID change, Cache Reset, or a failed transaction leaves the stable
// snapshot untouched (or, for a session change/Cache Reset, discards it as
// required by RFC 8210) and is never exposed half-applied.
type Synchronizer struct {
	mu      sync.RWMutex
	current *Snapshot
	pending *Snapshot
	txOpen  bool
	txErr   error
}

// Sync is an alias for Synchronizer.
type Sync = Synchronizer

// RTRSynchronizer is an alias for Synchronizer.
type RTRSynchronizer = Synchronizer

// NewSynchronizer returns an empty synchronizer.
func NewSynchronizer() *Synchronizer { return &Synchronizer{} }

// NewSync is an alias for NewSynchronizer.
func NewSync() *Synchronizer { return NewSynchronizer() }

// Snapshot returns the currently published immutable cache snapshot.  It never
// returns nil; an empty snapshot has Valid == false.
func (s *Synchronizer) Snapshot() *Snapshot {
	s.mu.RLock()
	defer s.mu.RUnlock()
	if s.current == nil {
		return &Snapshot{}
	}
	return s.current
}

// Current is an alias for Snapshot.
func (s *Synchronizer) Current() *Snapshot { return s.Snapshot() }

// State returns the published session ID, serial, and whether valid data is
// present.
func (s *Synchronizer) State() (sessionID uint16, serial uint32, valid bool) {
	snapshot := s.Snapshot()
	return snapshot.SessionID, snapshot.Serial, snapshot.Valid
}

// Query returns the appropriate query for the current cache state: a Reset
// Query when no valid snapshot exists, otherwise a Serial Query using the
// published session and serial.
func (s *Synchronizer) Query() PDU {
	if query, ok := s.SerialQuery(); ok {
		return query
	}
	return s.ResetQuery()
}

// SerialQuery builds a Serial Query from the published snapshot.  It returns
// false when no valid snapshot exists.
func (s *Synchronizer) SerialQuery() (PDU, bool) {
	snapshot := s.Snapshot()
	if !snapshot.Valid {
		return PDU{}, false
	}
	return NewSerialQuery(snapshot.SessionID, snapshot.Serial), true
}

// ResetQuery builds a Reset Query.
func (s *Synchronizer) ResetQuery() PDU {
	return NewResetQuery()
}

// Reset discards all published and pending cache data.  A router that receives
// a Cache Reset or detects a session change should send a Reset Query next.
func (s *Synchronizer) Reset() {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.current = nil
	s.pending = nil
	s.txOpen = false
	s.txErr = nil
}

// Apply feeds one received PDU to the synchronizer.  It returns nil for
// successful payload and control PDUs, and a *ProtocolError for protocol
// violations.  A failure during a transaction aborts the pending buffer; the
// published snapshot is not changed.
func (s *Synchronizer) Apply(pdu *PDU) error {
	if pdu == nil {
		return corruptf("nil PDU")
	}

	s.mu.Lock()
	defer s.mu.Unlock()

	switch pdu.Type {
	case TypeCacheResponse:
		s.begin(pdu.SessionID)
		return nil
	case TypeIPv4Prefix, TypeIPv6Prefix:
		return s.applyPrefix(pdu)
	case TypeASPA:
		return s.applyASPA(pdu)
	case TypeEndOfData:
		return s.end(pdu)
	case TypeCacheReset:
		s.current = nil
		s.pending = nil
		s.txOpen = false
		s.txErr = nil
		return nil
	case TypeErrorReport:
		s.pending = nil
		s.txOpen = false
		s.txErr = nil
		return &RemoteError{Code: pdu.ErrorCode, Text: pdu.ErrorText}
	case TypeSerialNotify:
		// A serial notify is only a hint to issue a Serial Query.
		return nil
	case TypeSerialQuery, TypeResetQuery:
		return &ProtocolError{
			Code:    CodeInvalidRequest,
			Message: fmt.Sprintf("%s is a router-to-cache PDU", pdu.Type),
		}
	default:
		return &ProtocolError{
			Code:    CodeUnsupportedPDUType,
			Message: pdu.Type.String(),
		}
	}
}

// ApplyAll applies all PDUs in order and stops at the first error.
func (s *Synchronizer) ApplyAll(pdus []PDU) error {
	for i := range pdus {
		if err := s.Apply(&pdus[i]); err != nil {
			return err
		}
	}
	return nil
}

// ApplyPDU is a value-taking convenience wrapper around Apply.
func (s *Synchronizer) ApplyPDU(pdu PDU) error {
	return s.Apply(&pdu)
}

func (s *Synchronizer) begin(sessionID uint16) {
	// A second Cache Response before End of Data supersedes the previous
	// partial transaction.  The old published snapshot remains untouched
	// when the session ID is unchanged.
	s.pending = nil
	s.txOpen = false
	s.txErr = nil

	if s.current != nil && s.current.Valid && s.current.SessionID == sessionID {
		s.pending = s.current.clone()
	} else {
		// New session (or no cache): RFC 8210 requires a full rebuild and
		// the old data must not remain visible.
		s.current = nil
		s.pending = newSnapshot(sessionID)
	}
	s.txOpen = true
}

func (s *Synchronizer) applyPrefix(pdu *PDU) error {
	if !s.txOpen {
		return corruptf("%s PDU outside a Cache Response transaction", pdu.Type)
	}
	if s.txErr != nil {
		return s.txErr
	}
	if pdu.Prefix == nil {
		return s.fail(corruptf("missing prefix payload in %s PDU", pdu.Type))
	}
	record := *pdu.Prefix
	if !record.Prefix.IsValid() {
		return s.fail(corruptf("invalid prefix in %s PDU", pdu.Type))
	}
	if record.Prefix.Addr().Zone() != "" {
		return s.fail(corruptf("prefix has a zone in %s PDU", pdu.Type))
	}
	prefix := record.Prefix
	bits := prefix.Bits()
	width := prefix.Addr().BitLen()
	if bits < 0 || bits > width {
		return s.fail(corruptf("invalid prefix length %d", bits))
	}
	prefix = prefix.Masked()
	if pdu.Type == TypeIPv4Prefix && !prefix.Addr().Is4() {
		return s.fail(corruptf("IPv4 Prefix PDU contains a non-IPv4 prefix"))
	}
	if pdu.Type == TypeIPv6Prefix && !prefix.Addr().Is6() {
		return s.fail(corruptf("IPv6 Prefix PDU contains a non-IPv6 prefix"))
	}
	max := int(record.MaxLength)
	if max == 0 && bits > 0 {
		max = bits
	}
	if bits < 0 || bits > width || max < bits || max > width {
		return s.fail(corruptf("invalid prefix length %d / maxLength %d", bits, max))
	}

	key := prefixKey{prefix: prefix, maxLength: uint8(max), asn: record.ASN}
	if record.Announce {
		if _, exists := s.pending.prefixes[key]; exists {
			return s.fail(corruptf("duplicate announcement for %s maxLength %d AS%d", prefix, max, record.ASN))
		}
		s.pending.prefixes[key] = PrefixRecord{
			Prefix:    prefix,
			MaxLength: uint8(max),
			ASN:       record.ASN,
		}
		return nil
	}
	if _, exists := s.pending.prefixes[key]; !exists {
		return s.fail(corruptf("withdrawal of unknown record %s maxLength %d AS%d", prefix, max, record.ASN))
	}
	delete(s.pending.prefixes, key)
	return nil
}

func (s *Synchronizer) applyASPA(pdu *PDU) error {
	if !s.txOpen {
		return corruptf("ASPA PDU outside a Cache Response transaction")
	}
	if s.txErr != nil {
		return s.txErr
	}
	if pdu.ASPA == nil {
		return s.fail(corruptf("missing ASPA payload"))
	}
	record := pdu.ASPA
	if record.Customer == 0 {
		return s.fail(corruptf("ASPA PDU has zero customer ASN"))
	}
	if record.Announce {
		providers, err := normalizeProviders(record.Providers)
		if err != nil {
			return s.fail(err)
		}
		for _, provider := range providers {
			if provider == record.Customer {
				return s.fail(corruptf("ASPA record for AS%d lists itself as a provider", record.Customer))
			}
		}
		s.pending.aspas[record.Customer] = ASPARecord{
			Customer:  record.Customer,
			Providers: providers,
		}
		return nil
	}
	if _, exists := s.pending.aspas[record.Customer]; !exists {
		return s.fail(corruptf("withdrawal of unknown ASPA record for AS%d", record.Customer))
	}
	delete(s.pending.aspas, record.Customer)
	return nil
}

func (s *Synchronizer) end(pdu *PDU) error {
	if !s.txOpen {
		return corruptf("End of Data outside a Cache Response transaction")
	}
	if s.txErr != nil {
		err := s.txErr
		s.pending = nil
		s.txOpen = false
		s.txErr = nil
		return err
	}
	expectedSession := s.pending.SessionID
	if pdu.SessionID != s.pending.SessionID {
		s.pending = nil
		s.txOpen = false
		return corruptf("End of Data session %d does not match Cache Response session %d", pdu.SessionID, expectedSession)
	}
	s.pending.Serial = pdu.Serial
	s.pending.Valid = true
	s.current = s.pending
	s.pending = nil
	s.txOpen = false
	s.txErr = nil
	return nil
}

func (s *Synchronizer) fail(err error) error {
	s.txErr = err
	return err
}

func normalizeProviders(providers []uint32) ([]uint32, error) {
	if len(providers) == 0 {
		return nil, nil
	}
	out := append([]uint32(nil), providers...)
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	write := 0
	for _, asn := range out {
		if asn == 0 {
			return nil, corruptf("ASPA record contains AS 0")
		}
		if write > 0 && out[write-1] == asn {
			continue
		}
		out[write] = asn
		write++
	}
	return out[:write], nil
}

// PrefixRecordFromPDU converts a decoded prefix PDU into a cache record.
func PrefixRecordFromPDU(pdu *PDU) (PrefixRecord, bool) {
	if pdu == nil || pdu.Prefix == nil || !pdu.Prefix.Prefix.IsValid() {
		return PrefixRecord{}, false
	}
	prefix := pdu.Prefix.Prefix.Masked()
	max := pdu.Prefix.MaxLength
	if max == 0 && prefix.Bits() > 0 {
		max = uint8(prefix.Bits())
	}
	return PrefixRecord{Prefix: prefix, MaxLength: max, ASN: pdu.Prefix.ASN}, true
}

// PrefixRecordFromNetip is a small constructor useful in tests and adapters.
func PrefixRecordFromNetip(prefix netip.Prefix, maxLength uint8, asn uint32) PrefixRecord {
	if maxLength == 0 && prefix.Bits() > 0 {
		maxLength = uint8(prefix.Bits())
	}
	return PrefixRecord{Prefix: prefix.Masked(), MaxLength: maxLength, ASN: asn}
}
