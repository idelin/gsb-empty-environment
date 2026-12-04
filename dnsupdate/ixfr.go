package dnsupdate

// IXFR is one RFC 1995 incremental zone transfer change set describing a
// single successful UPDATE transaction.
type IXFR struct {
	// OldSOA and NewSOA are the apex SOA records before and after the
	// transaction (serial and TTL preserved).
	OldSOA RR
	NewSOA RR
	// Deleted and Added hold the non-SOA records removed or inserted by
	// the transaction using their post-transaction owner names and TTLs.
	Deleted []RR
	Added   []RR
}

// OldSerial is a convenience accessor for the pre-transaction SOA serial.
func (x *IXFR) OldSerial() uint32 {
	s, err := ParseSOA(x.OldSOA.RData)
	if err != nil {
		return 0
	}
	return s.Serial
}

// NewSerial is a convenience accessor for the post-transaction SOA serial.
func (x *IXFR) NewSerial() uint32 {
	s, err := ParseSOA(x.NewSOA.RData)
	if err != nil {
		return 0
	}
	return s.Serial
}

// Marshal renders the change set as the body of an RFC 1995 IXFR response:
// an IXFR question followed by old-SOA, deletions, new-SOA, additions.
func (x *IXFR) Marshal() ([]byte, error) {
	m := &Message{}
	m.Header.SetOpcode(OpcodeQuery)
	m.Header.QDCount = 1
	m.Questions = []Question{{
		Name:  x.NewSOA.Name,
		Type:  TypeIXFR,
		Class: x.NewSOA.Class,
	}}
	answers := make([]RR, 0, 2+len(x.Deleted)+len(x.Added))
	answers = append(answers, x.OldSOA)
	answers = append(answers, x.Deleted...)
	answers = append(answers, x.NewSOA)
	answers = append(answers, x.Added...)
	m.Answers = answers
	m.Header.ANCount = uint16(len(answers))
	return m.Pack()
}

// IXFRHistory returns a copy of the retained IXFR change sets, oldest first.
func (z *Zone) IXFRHistory() []IXFR {
	z.mu.RLock()
	defer z.mu.RUnlock()
	out := make([]IXFR, len(z.history))
	for i, h := range z.history {
		out[i] = copyIXFR(h)
	}
	return out
}

// SetIXFRHistorySize bounds the number of change sets retained per zone.
func (z *Zone) SetIXFRHistorySize(n int) {
	z.mu.Lock()
	defer z.mu.Unlock()
	if n < 0 {
		n = 0
	}
	z.maxHist = n
	if len(z.history) > n {
		z.history = append([]IXFR(nil), z.history[len(z.history)-n:]...)
	}
}

func copyIXFR(x IXFR) IXFR {
	cp := IXFR{
		OldSOA:  copyRR(x.OldSOA),
		NewSOA:  copyRR(x.NewSOA),
		Deleted: make([]RR, len(x.Deleted)),
		Added:   make([]RR, len(x.Added)),
	}
	for i, rr := range x.Deleted {
		cp.Deleted[i] = copyRR(rr)
	}
	for i, rr := range x.Added {
		cp.Added[i] = copyRR(rr)
	}
	return cp
}

func copyRR(rr RR) RR {
	cp := rr
	cp.RData = append([]byte(nil), rr.RData...)
	return cp
}
