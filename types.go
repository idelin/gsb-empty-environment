// Package igmpv3 implements the multicast-router side of IGMPv3 (RFC 3376).
//
// The package is intentionally independent of any socket, timer or routing
// stack. Callers feed membership records and queries into a Router and receive
// query messages to transmit. Time is virtual: Advance and AdvanceTo move the
// router clock, making the state machine deterministic and easy to embed in a
// control-plane event loop.
package igmpv3

import (
	"encoding/binary"
	"fmt"
	"net"
	"net/netip"
	"sort"
	"time"
)

// Source and Group are IPv4 addresses. A zero (invalid) Group denotes the
// wildcard used by a general query.
type Source = netip.Addr
type Group = netip.Addr

// FilterMode is the router filter mode for one group on one interface.
type FilterMode uint8

const (
	FilterModeInclude FilterMode = iota
	FilterModeExclude

	// Short aliases, useful in tables mirroring RFC 3376.
	Include     = FilterModeInclude
	Exclude     = FilterModeExclude
	INCLUDE     = FilterModeInclude
	EXCLUDE     = FilterModeExclude
	ModeInclude = FilterModeInclude
	ModeExclude = FilterModeExclude
)

func (m FilterMode) String() string {
	switch m {
	case FilterModeInclude:
		return "INCLUDE"
	case FilterModeExclude:
		return "EXCLUDE"
	default:
		return fmt.Sprintf("FilterMode(%d)", uint8(m))
	}
}

// RecordType is an IGMPv3 group-record type (RFC 3376 section 4.2.12).
type RecordType uint8

const (
	RecordModeIsInclude       RecordType = 1
	RecordModeIsExclude       RecordType = 2
	RecordChangeToIncludeMode RecordType = 3
	RecordChangeToExcludeMode RecordType = 4
	RecordAllowNewSources     RecordType = 5
	RecordBlockOldSources     RecordType = 6

	// Names matching the protocol terms.
	ModeIsInclude       = RecordModeIsInclude
	ModeIsExclude       = RecordModeIsExclude
	ChangeToIncludeMode = RecordChangeToIncludeMode
	ChangeToExcludeMode = RecordChangeToExcludeMode
	AllowNewSources     = RecordAllowNewSources
	BlockOldSources     = RecordBlockOldSources
	IS_IN               = RecordModeIsInclude
	IS_EX               = RecordModeIsExclude
	TO_IN               = RecordChangeToIncludeMode
	TO_EX               = RecordChangeToExcludeMode
	ALLOW               = RecordAllowNewSources
	BLOCK               = RecordBlockOldSources
)

func (t RecordType) String() string {
	switch t {
	case RecordModeIsInclude:
		return "MODE_IS_INCLUDE"
	case RecordModeIsExclude:
		return "MODE_IS_EXCLUDE"
	case RecordChangeToIncludeMode:
		return "CHANGE_TO_INCLUDE_MODE"
	case RecordChangeToExcludeMode:
		return "CHANGE_TO_EXCLUDE_MODE"
	case RecordAllowNewSources:
		return "ALLOW_NEW_SOURCES"
	case RecordBlockOldSources:
		return "BLOCK_OLD_SOURCES"
	default:
		return fmt.Sprintf("RecordType(%d)", uint8(t))
	}
}

// GroupRecord is one group record from an IGMPv3 Membership Report.
type GroupRecord struct {
	Type    RecordType
	Sources []Source
}

// Record is an alias for GroupRecord.
type Record = GroupRecord

// NewRecord builds a GroupRecord.
func NewRecord(typ RecordType, sources ...Source) GroupRecord {
	return GroupRecord{Type: typ, Sources: sources}
}

// QueryKind distinguishes the three IGMPv3 query forms.
type QueryKind uint8

const (
	QueryGeneral QueryKind = iota
	QueryGroupSpecific
	QueryGroupAndSourceSpecific

	GeneralQuery                = QueryGeneral
	GroupSpecificQuery          = QueryGroupSpecific
	GroupAndSourceSpecificQuery = QueryGroupAndSourceSpecific
)

func (k QueryKind) String() string {
	switch k {
	case QueryGeneral:
		return "GENERAL_QUERY"
	case QueryGroupSpecific:
		return "GROUP_SPECIFIC_QUERY"
	case QueryGroupAndSourceSpecific:
		return "GROUP_AND_SOURCE_SPECIFIC_QUERY"
	default:
		return fmt.Sprintf("QueryKind(%d)", uint8(k))
	}
}

// Query is both an outgoing query to transmit and an incoming query accepted
// by ReceiveQuery. A general query has an invalid Group. For incoming queries,
// Querier is the source address of the sending router. Time is set on emitted
// queries and Retransmission is zero for the first query of a burst.
type Query struct {
	Kind            QueryKind
	Version         uint8
	Querier         Source
	Group           Group
	Sources         []Source
	Suppress        bool
	MaxResponseCode uint8
	MaxResponseTime time.Duration
	Time            time.Time
	Retransmission  int
}

// SuppressRouterSideProcessing reports the RFC 3376 S flag.
func (q Query) SuppressRouterSideProcessing() bool { return q.Suppress }

// SFlag reports the RFC 3376 S flag.
func (q Query) SFlag() bool { return q.Suppress }

// IsGeneral reports whether q is a general query.
func (q Query) IsGeneral() bool { return !q.Group.IsValid() }

// IGMP version constants used by Report and compatibility tracking.
const (
	IGMPv1 uint8 = 1
	IGMPv2 uint8 = 2
	IGMPv3 uint8 = 3
)

// CompatibilityMode is the oldest IGMP version being accommodated.
type CompatibilityMode uint8

const (
	CompatIGMPv1 CompatibilityMode = CompatibilityMode(IGMPv1)
	CompatIGMPv2 CompatibilityMode = CompatibilityMode(IGMPv2)
	CompatIGMPv3 CompatibilityMode = CompatibilityMode(IGMPv3)
)

func (m CompatibilityMode) String() string {
	switch m {
	case CompatIGMPv1:
		return "IGMPv1"
	case CompatIGMPv2:
		return "IGMPv2"
	case CompatIGMPv3:
		return "IGMPv3"
	default:
		return fmt.Sprintf("CompatibilityMode(%d)", uint8(m))
	}
}

// Report is a membership report. Version 1 and 2 reports only carry Group and
// put the group into older-version host compatibility mode. Version 3 reports
// carry a group record.
type Report struct {
	Version uint8
	Group   Group
	Record  GroupRecord
}

// SourceState is a snapshot of one source record.
type SourceState struct {
	Source    Source
	Timer     time.Duration
	ExpiresAt time.Time
	// Excluded is true for the Y set of an EXCLUDE state (timer == 0).
	Excluded bool
}

// GroupState is a snapshot of the router state for one group.
//
// For EXCLUDE, X and Y are disjoint: X contains sources with running timers
// and Y contains sources with zero timers.
type GroupState struct {
	Group          Group
	FilterMode     FilterMode
	Mode           FilterMode
	GroupTimer     time.Duration
	GroupExpiresAt time.Time
	Sources        []SourceState
	SourceList     []Source
	X              []Source
	Y              []Source

	Compatibility         CompatibilityMode
	OlderVersionHostTimer time.Duration
}

// SourceTimer returns the remaining timer for src and whether src is present.
func (s GroupState) SourceTimer(src Source) (time.Duration, bool) {
	for _, item := range s.Sources {
		if item.Source == src {
			return item.Timer, true
		}
	}
	return 0, false
}

// ParseSource parses an IPv4 source address.
func ParseSource(s string) (Source, error) {
	addr, err := netip.ParseAddr(s)
	if err != nil {
		return Source{}, err
	}
	return addr.Unmap(), nil
}

// MustParseSource is ParseSource with panic on error.
func MustParseSource(s string) Source {
	addr, err := ParseSource(s)
	if err != nil {
		panic(err)
	}
	return addr
}

// SourceFromIP converts a net.IP to a Source.
func SourceFromIP(ip net.IP) Source {
	addr, ok := netip.AddrFromSlice(ip)
	if !ok {
		return Source{}
	}
	return addr.Unmap()
}

// SourceFromBytes converts four IPv4 bytes to a Source.
func SourceFromBytes(b []byte) Source {
	if len(b) != 4 {
		return Source{}
	}
	addr := netip.AddrFrom4([4]byte{b[0], b[1], b[2], b[3]})
	return addr
}

// SourceFromUint32 converts a host-order IPv4 address to a Source.
func SourceFromUint32(v uint32) Source {
	var b [4]byte
	binary.BigEndian.PutUint32(b[:], v)
	return netip.AddrFrom4(b)
}

// Uint32 returns the host-order IPv4 representation of an IPv4 address.
func Uint32(s Source) uint32 {
	if !s.Is4() {
		return 0
	}
	b := s.As4()
	return binary.BigEndian.Uint32(b[:])
}

func uniqueSources(in []Source) []Source {
	if len(in) == 0 {
		return nil
	}
	seen := make(map[Source]struct{}, len(in))
	out := make([]Source, 0, len(in))
	for _, src := range in {
		if !src.IsValid() {
			continue
		}
		if _, ok := seen[src]; ok {
			continue
		}
		seen[src] = struct{}{}
		out = append(out, src)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Compare(out[j]) < 0 })
	return out
}

func sourceSet(in []Source) map[Source]struct{} {
	set := make(map[Source]struct{}, len(in))
	for _, src := range in {
		if src.IsValid() {
			set[src] = struct{}{}
		}
	}
	return set
}

func sortedSourceMap(in map[Source]struct{}) []Source {
	out := make([]Source, 0, len(in))
	for src := range in {
		out = append(out, src)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Compare(out[j]) < 0 })
	return out
}

// DecodeMaxResponseCode decodes the IGMPv3 floating-point Max Resp Code into a
// duration. Values below 128 are in units of 100 milliseconds.
func DecodeMaxResponseCode(code uint8) time.Duration {
	if code < 128 {
		return time.Duration(code) * 100 * time.Millisecond
	}
	exp := int(code>>4) & 0x7
	mant := int(code & 0xf)
	deciseconds := (mant | 0x10) << (exp + 3)
	return time.Duration(deciseconds) * 100 * time.Millisecond
}

// EncodeMaxResponseCode encodes a duration into an IGMPv3 Max Resp Code,
// rounding up to the smallest representable value.
func EncodeMaxResponseCode(d time.Duration) uint8 {
	if d <= 0 {
		return 0
	}
	ds := uint64((d + 99*time.Millisecond) / (100 * time.Millisecond))
	if ds < 128 {
		return uint8(ds)
	}
	for exp := uint(0); exp <= 7; exp++ {
		for mant := uint64(0); mant < 16; mant++ {
			v := (mant | 0x10) << (exp + 3)
			if v >= ds {
				return uint8(0x80 | (exp << 4) | uint(mant))
			}
		}
	}
	return 0xff
}
