package bmp

// Statistic type codes (RFC 7854 section 3.8.1, Table 5).
const (
	StatRejectedPrefixes        uint16 = 0
	StatDuplicatePrefixAdvert   uint16 = 1
	StatDuplicatePrefixWithdraw uint16 = 2
	StatInvalidClusterList      uint16 = 3
	StatInvalidASPath           uint16 = 4
	StatInvalidOriginatorID     uint16 = 5
	StatInvalidASConfedLoop     uint16 = 6
	StatRoutesInAdjRIBIn        uint16 = 7
	StatRoutesInLocRIB          uint16 = 8
	StatRoutesPerAFISAFIAdjIn   uint16 = 9
	StatRoutesPerAFISAFILocRIB  uint16 = 10
	StatUpdatesTreatedWithdraw  uint16 = 11
	StatPrefixesTreatedWithdraw uint16 = 12
	StatDuplicateUpdateMessages uint16 = 13
)

// StatKind distinguishes monotonic counters from instantaneous gauges.
type StatKind uint8

const (
	StatKindCounter StatKind = iota
	StatKindGauge
)

// StatMeta describes one of the 14 defined statistic types.
type StatMeta struct {
	Name   string
	Kind   StatKind
	PerAFI bool
}

var statMeta = map[uint16]StatMeta{
	StatRejectedPrefixes:        {"rejected-prefixes", StatKindCounter, false},
	StatDuplicatePrefixAdvert:   {"duplicate-prefix-advertisements", StatKindCounter, false},
	StatDuplicatePrefixWithdraw: {"duplicate-prefix-withdrawals", StatKindCounter, false},
	StatInvalidClusterList:      {"invalid-cluster-list-discards", StatKindCounter, false},
	StatInvalidASPath:           {"invalid-as-path-discards", StatKindCounter, false},
	StatInvalidOriginatorID:     {"invalid-originator-id-discards", StatKindCounter, false},
	StatInvalidASConfedLoop:     {"invalid-as-confed-loop-discards", StatKindCounter, false},
	StatRoutesInAdjRIBIn:        {"routes-in-adj-rib-in", StatKindGauge, false},
	StatRoutesInLocRIB:          {"routes-in-loc-rib", StatKindGauge, false},
	StatRoutesPerAFISAFIAdjIn:   {"routes-per-afi-safi-adj-rib-in", StatKindGauge, true},
	StatRoutesPerAFISAFILocRIB:  {"routes-per-afi-safi-loc-rib", StatKindGauge, true},
	StatUpdatesTreatedWithdraw:  {"updates-treated-as-withdraw", StatKindCounter, false},
	StatPrefixesTreatedWithdraw: {"prefixes-treated-as-withdraw", StatKindCounter, false},
	StatDuplicateUpdateMessages: {"duplicate-update-messages", StatKindCounter, false},
}

// StatInfo returns the metadata of a defined statistic type.
func StatInfo(typ uint16) (StatMeta, bool) {
	m, ok := statMeta[typ]
	return m, ok
}

// StatCounter is one TLV inside a Stats Report.
type StatCounter struct {
	Type  uint16
	AFI   uint16
	SAFI  uint8
	Value uint64
}

// StatsReport (RFC 7854 section 3.8).
type StatsReport struct {
	Peer     PeerHeader
	Counters []StatCounter
}

func decodeStats(ph PeerHeader, body []byte) (*StatsReport, error) {
	if len(body) < 4 {
		return nil, ErrTruncated
	}
	count := be.Uint32(body[0:4])
	b := body[4:]
	r := &StatsReport{Peer: ph}
	for i := uint32(0); i < count; i++ {
		if len(b) < 4 {
			return nil, ErrTruncated
		}
		typ := be.Uint16(b[0:2])
		length := be.Uint16(b[2:4])
		b = b[4:]
		if int(length) > len(b) {
			return nil, ErrTruncated
		}
		meta, ok := statMeta[typ]
		if !ok {
			return nil, ErrInvalidStats
		}
		c := StatCounter{Type: typ}
		switch {
		case meta.PerAFI:
			if length != 11 {
				return nil, ErrInvalidStats
			}
			c.AFI = be.Uint16(b[0:2])
			c.SAFI = b[2]
			// AFI (2) + SAFI (1) + counter (4) + four unused trailing octets.
			c.Value = uint64(be.Uint32(b[3:7]))
		case length == 4:
			c.Value = uint64(be.Uint32(b[0:4]))
		case length == 8:
			c.Value = be.Uint64(b[0:8])
		default:
			return nil, ErrInvalidStats
		}
		r.Counters = append(r.Counters, c)
		b = b[length:]
	}
	if len(b) != 0 {
		return nil, ErrLength
	}
	return r, nil
}

func (r *StatsReport) encode() []byte {
	bodyLen := 4
	for _, c := range r.Counters {
		meta, ok := statMeta[c.Type]
		if !ok {
			panic(ErrInvalidStats)
		}
		if meta.PerAFI {
			bodyLen += 4 + 11
		} else {
			bodyLen += 4 + 4
		}
	}
	total := CommonHeaderLen + PeerHeaderLen + bodyLen
	buf := make([]byte, total)
	encodeCommonHeader(buf, uint32(total), MsgStatsReport)
	if err := r.Peer.encode(buf[CommonHeaderLen:]); err != nil {
		panic(err)
	}
	off := CommonHeaderLen + PeerHeaderLen
	be.PutUint32(buf[off:], uint32(len(r.Counters)))
	off += 4
	for _, c := range r.Counters {
		meta := statMeta[c.Type]
		be.PutUint16(buf[off:], c.Type)
		if meta.PerAFI {
			be.PutUint16(buf[off+2:], 11)
			be.PutUint16(buf[off+4:], c.AFI)
			buf[off+6] = c.SAFI
			be.PutUint32(buf[off+7:], uint32(c.Value))
			be.PutUint32(buf[off+11:], 0)
			off += 4 + 11
		} else {
			be.PutUint16(buf[off+2:], 4)
			be.PutUint32(buf[off+4:], uint32(c.Value))
			off += 4 + 4
		}
	}
	return buf
}
