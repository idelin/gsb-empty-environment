package dnsupdate

// Apply executes a decoded RFC 2136 UPDATE message against the zone.
//
// The transaction is all-or-nothing: prerequisites (section 3.2) and the
// prescan (section 3.5) run against a private snapshot, and only after both
// pass is the update section applied and committed. Any failure returns the
// corresponding RCODE and leaves the zone byte-for-byte unchanged.
//
// On success the apex SOA serial is incremented per RFC 1982 and an RFC 1995
// IXFR change set is recorded (unless the transaction made no changes).
func (z *Zone) Apply(m *Message) (rcode uint8, ixfr *IXFR) {
	z.mu.Lock()
	defer z.mu.Unlock()

	if m == nil || m.Header.Opcode() != OpcodeUpdate {
		return RcodeFormErr, nil
	}
	zone, ok := m.Zone()
	if !ok || zone.Type != TypeSOA {
		return RcodeFormErr, nil
	}
	zone.Name = canonicalName(zone.Name)
	if zone.Name != z.data.origin || zone.Class != z.data.class {
		return RcodeNotZone, nil
	}

	// Private working copy: nothing here is visible until commit.
	work := z.data.clone()

	if rc := checkPrerequisites(work, zone.Class, m.Prerequisites()); rc != RcodeNoError {
		return rc, nil
	}
	if rc := prescan(work, zone.Class, m.Updates()); rc != RcodeNoError {
		return rc, nil
	}

	oldSOA := work.soa()
	if _, err := ParseSOA(oldSOA.RData); err != nil {
		return RcodeServFail, nil
	}

	tx := &txn{
		work:    work,
		added:   map[string][]RR{},
		deleted: map[string][]RR{},
	}
	for _, rr := range m.Updates() {
		rr.Name = canonicalName(rr.Name)
		switch rr.Class {
		case zone.Class:
			tx.applyAdd(rr)
		case ClassANY:
			if rr.Type == TypeANY {
				tx.applyDeleteName(rr.Name)
			} else {
				tx.applyDeleteRRset(rr.Name, rr.Type)
			}
		case ClassNONE:
			tx.applyDeleteRR(rr)
		}
	}

	if !tx.changed() {
		// All operations were no-ops (duplicates, ignored CNAMEs, empty
		// deletions). The zone is untouched: no serial bump, no IXFR.
		return RcodeNoError, nil
	}

	currentSOA := work.soa()
	currentSOAParsed, err := ParseSOA(currentSOA.RData)
	if err != nil {
		return RcodeServFail, nil
	}
	// Every committed change bumps the serial by one (RFC 1982), on top of
	// any user-supplied serial increase that replaced the SOA.
	newSerial := IncrementSerial(currentSOAParsed.Serial)
	// Preserve any user-supplied SOA field changes (mname, timers, ...),
	// rewriting only the serial.
	newSOARData, err := withSOASerial(currentSOA.RData, newSerial)
	if err != nil {
		return RcodeServFail, nil
	}
	newSOA := currentSOA
	newSOA.RData = newSOARData
	work.names[work.origin][TypeSOA] = []RR{newSOA}

	change := IXFR{
		OldSOA:  copyRR(oldSOA),
		NewSOA:  copyRR(newSOA),
		Deleted: tx.flatten(tx.deleted),
		Added:   tx.flatten(tx.added),
	}

	// Commit: swap the published state to the working snapshot.
	z.data = work
	if z.maxHist > 0 {
		z.history = append(z.history, change)
		if len(z.history) > z.maxHist {
			z.history = z.history[len(z.history)-z.maxHist:]
		}
	}
	return RcodeNoError, &change
}

// Process decodes a raw UPDATE message, applies it and returns the packed
// response message plus the resulting IXFR (nil for failures or no-ops).
func (z *Zone) Process(wire []byte) (resp []byte, rcode uint8, ixfr *IXFR, err error) {
	m, perr := Unpack(wire)
	if perr != nil {
		fallback := &Message{}
		if len(wire) >= 2 {
			fallback.Header.ID = uint16(wire[0])<<8 | uint16(wire[1])
		}
		fallback.Header.SetOpcode(OpcodeUpdate)
		fallback.Header.SetQR(true)
		fallback.Header.SetRcode(RcodeFormErr)
		out, _ := fallback.Pack()
		return out, RcodeFormErr, nil, perr
	}
	rc, change := z.Apply(m)
	out, perr := m.Response(rc).Pack()
	if perr != nil {
		return nil, RcodeServFail, nil, perr
	}
	return out, rc, change, nil
}

// txn accumulates the per-transaction change sets and mutates the working
// zone snapshot.
type txn struct {
	work    *zoneData
	added   map[string][]RR
	deleted map[string][]RR
}

func (t *txn) changed() bool {
	return len(t.added) > 0 || len(t.deleted) > 0
}

func (t *txn) flatten(groups map[string][]RR) []RR {
	var out []RR
	for _, rrs := range groups {
		out = append(out, rrs...)
	}
	return out
}

func (t *txn) trackAdd(rr RR) {
	key := rr.Name + "|" + typeKey(rr.Type)
	t.added[key] = append(t.added[key], copyRR(rr))
}

func (t *txn) trackDelete(rr RR) {
	key := rr.Name + "|" + typeKey(rr.Type)
	t.deleted[key] = append(t.deleted[key], copyRR(rr))
}

func typeKey(rtype uint16) string {
	return string([]byte{byte(rtype >> 8), byte(rtype)})
}

// applyAdd implements RFC 2136 section 3.4.2.
func (t *txn) applyAdd(rr RR) {
	existing := t.work.lookupRRset(rr.Name, rr.Type)

	// Section 3.4.2.3: SOA updates are only accepted at the apex with a
	// monotonically increasing serial (RFC 1982).
	if rr.Type == TypeSOA {
		if rr.Name != t.work.origin || len(existing) == 0 {
			return
		}
		old, err := ParseSOA(existing[0].RData)
		if err != nil {
			return
		}
		incoming, err := ParseSOA(rr.RData)
		if err != nil || !SerialGreater(incoming.Serial, old.Serial) {
			return
		}
		t.trackDelete(existing[0])
		t.trackAdd(rr)
		t.work.names[rr.Name][TypeSOA] = []RR{rr}
		return
	}

	// Section 3.4.2.2: CNAME exclusivity.
	if rr.Type == TypeCNAME {
		if len(existing) > 0 {
			// Duplicate CNAME RR is ignored; an existing different CNAME
			// (or any conflict) is ignored rather than overwriting.
			for _, e := range existing {
				if rrEqual(e, rr) {
					return
				}
			}
			return
		}
		if t.work.nameExists(rr.Name) {
			// Other RRsets already own the name: ignore per section
			// 3.4.2.2 instead of destroying zone content.
			return
		}
		t.trackAdd(rr)
		t.work.put(rr)
		return
	}

	// A non-CNAME RR cannot share a name with an existing CNAME RRset.
	if cname := t.work.lookupRRset(rr.Name, TypeCNAME); len(cname) > 0 {
		return
	}

	// Duplicate RRs (same owner, type and RDATA) are silently ignored.
	for _, e := range existing {
		if rrEqual(e, rr) {
			return
		}
	}
	t.trackAdd(rr)
	t.work.put(rr)
}

// applyDeleteRRset implements section 3.4.3.1 (CLASS=ANY, TYPE!=ANY).
func (t *txn) applyDeleteRRset(name string, rtype uint16) {
	existing := t.work.lookupRRset(name, rtype)
	if len(existing) == 0 {
		return
	}
	// The apex SOA and the apex's last NS RRset can never be removed.
	if name == t.work.origin && (rtype == TypeSOA || rtype == TypeNS) {
		return
	}
	for _, rr := range existing {
		t.trackDelete(rr)
	}
	delete(t.work.names[name], rtype)
	t.cleanupName(name)
}

// applyDeleteName implements section 3.4.3.2 (CLASS=ANY, TYPE=ANY).
func (t *txn) applyDeleteName(name string) {
	sets, ok := t.work.names[name]
	if !ok {
		return
	}
	for rtype, rrs := range sets {
		// Apex SOA and apex NS records are protected.
		if name == t.work.origin && (rtype == TypeSOA || rtype == TypeNS) {
			continue
		}
		for _, rr := range rrs {
			t.trackDelete(rr)
		}
		delete(sets, rtype)
	}
	t.cleanupName(name)
}

// applyDeleteRR implements section 3.4.3.3 (CLASS=NONE): delete one exact RR.
func (t *txn) applyDeleteRR(rr RR) {
	existing := t.work.lookupRRset(rr.Name, rr.Type)
	if len(existing) == 0 {
		return
	}
	idx := -1
	for i, e := range existing {
		if rrEqual(e, rr) {
			idx = i
			break
		}
	}
	if idx < 0 {
		return
	}
	// Never remove the apex SOA or the last apex NS record.
	if rr.Name == t.work.origin && (rr.Type == TypeSOA || rr.Type == TypeNS) && len(existing) == 1 {
		return
	}
	t.trackDelete(existing[idx])
	updated := append(existing[:idx], existing[idx+1:]...)
	if len(updated) == 0 {
		delete(t.work.names[rr.Name], rr.Type)
	} else {
		t.work.names[rr.Name][rr.Type] = updated
	}
	t.cleanupName(rr.Name)
}

// cleanupName drops empty owner-name maps so name-existence stays accurate.
func (t *txn) cleanupName(name string) {
	if sets, ok := t.work.names[name]; ok && len(sets) == 0 {
		delete(t.work.names, name)
	}
}
