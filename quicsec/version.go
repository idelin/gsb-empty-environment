package quicsec

import (
	"errors"
	"fmt"
)

// Version-related errors.
var (
	ErrVersionDowngrade = errors.New("quicsec: version negotiation downgrade check failed")
	ErrTransportParam   = errors.New("quicsec: malformed transport parameter block")
)

// GreaseVersionMask matches the "Reserved for Greasing" QUIC versions
// 0x?a?a?a?a defined in RFC 9000 section 15.1.
const GreaseVersionMask uint32 = 0x0a0a0a0a

// IsGreasingVersion reports whether v is a greasing version of the form
// 0x?a?a?a?a. Such values are ignored during version validation.
func IsGreasingVersion(v uint32) bool {
	return v&GreaseVersionMask == GreaseVersionMask
}

// IsDraftVersion reports whether v is an experimental draft version
// (0xff0000??, RFC 9000 section 15.1). Drafts are rejected by the default
// policy so an attacker cannot force a rollback to a weaker draft.
func IsDraftVersion(v uint32) bool {
	return v&0xffffff00 == 0xff000000
}

// VersionNegotiationPacket is the parsed content of a Version Negotiation
// packet (RFC 9000 section 17.2.1): fixed form bit, zero version, two
// connection IDs and a list of server-supported versions.
type VersionNegotiationPacket struct {
	DCID     []byte
	SCID     []byte
	Versions []uint32 // raw list, greasing versions retained
}

// ParseVersionNegotiation parses a Version Negotiation packet. It rejects
// truncated payloads, wrong form/version, oversized connection IDs, a
// non-multiple-of-four version list, empty lists and zero-valued entries.
func ParseVersionNegotiation(datagram []byte) (*VersionNegotiationPacket, error) {
	// 1 byte flags + 4 zero version + 1 DCID len + 1 SCID len + >=4 versions
	if len(datagram) < 11 {
		return nil, ErrVersionNegotiation
	}
	first := datagram[0]
	if first&0x80 == 0 {
		return nil, fmt.Errorf("%w: header form bit is zero", ErrVersionNegotiation)
	}
	rest := datagram[1:]
	// Version field must be 0x00000000.
	if rest[0] != 0 || rest[1] != 0 || rest[2] != 0 || rest[3] != 0 {
		return nil, fmt.Errorf("%w: version field is not zero", ErrVersionNegotiation)
	}
	rest = rest[4:]

	dcid, rest, err := readCID(rest)
	if err != nil {
		return nil, fmt.Errorf("%w: DCID: %v", ErrVersionNegotiation, err)
	}
	scid, rest, err := readCID(rest)
	if err != nil {
		return nil, fmt.Errorf("%w: SCID: %v", ErrVersionNegotiation, err)
	}

	if len(rest) == 0 || len(rest)%4 != 0 {
		return nil, fmt.Errorf("%w: version list missing or not a multiple of 4 bytes", ErrVersionNegotiation)
	}
	versions := make([]uint32, 0, len(rest)/4)
	for len(rest) > 0 {
		v := uint32(rest[0])<<24 | uint32(rest[1])<<16 | uint32(rest[2])<<8 | uint32(rest[3])
		if v == VersionNegotiation {
			return nil, fmt.Errorf("%w: version list contains reserved zero version", ErrVersionNegotiation)
		}
		versions = append(versions, v)
		rest = rest[4:]
	}

	return &VersionNegotiationPacket{DCID: dcid, SCID: scid, Versions: versions}, nil
}

// FilterGreasedVersions returns vs with all greasing versions removed.
func FilterGreasedVersions(vs []uint32) []uint32 {
	out := make([]uint32, 0, len(vs))
	for _, v := range vs {
		if !IsGreasingVersion(v) {
			out = append(out, v)
		}
	}
	return out
}

// VersionInformation mirrors the version_information transport parameter
// (id 0x00, RFC 9368 section 4): a 4-byte Chosen Version followed by zero or
// more 4-byte Available Versions.
type VersionInformation struct {
	Chosen uint32
	Others []uint32
}

// EncodeVersionInformation encodes the parameter value (without the
// parameter id and length prefix).
func EncodeVersionInformation(vi VersionInformation) []byte {
	buf := make([]byte, 0, 4+4*len(vi.Others))
	buf = appendU32(buf, vi.Chosen)
	for _, v := range vi.Others {
		buf = appendU32(buf, v)
	}
	return buf
}

// DecodeVersionInformation decodes the value of a version_information
// transport parameter.
func DecodeVersionInformation(raw []byte) (*VersionInformation, error) {
	if len(raw) < 4 || (len(raw)-4)%4 != 0 {
		return nil, fmt.Errorf("%w: version_information value length invalid", ErrTransportParam)
	}
	vi := &VersionInformation{Chosen: readU32(raw[:4])}
	for i := 4; i < len(raw); i += 4 {
		vi.Others = append(vi.Others, readU32(raw[i:i+4]))
	}
	if IsGreasingVersion(vi.Chosen) {
		return nil, fmt.Errorf("%w: chosen version must not be a greasing value", ErrTransportParam)
	}
	return vi, nil
}

// FindTransportParameter scans a QUIC transport parameter block
// (RFC 9000 section 18.2: varint id, varint length, value) and returns the
// value of the first parameter with the given id, or nil when absent.
func FindTransportParameter(params []byte, id uint64) ([]byte, error) {
	for len(params) > 0 {
		pid, n, err := DecodeVarInt(params)
		if err != nil {
			return nil, fmt.Errorf("%w: parameter id: %v", ErrTransportParam, err)
		}
		params = params[n:]
		plen, n, err := DecodeVarInt(params)
		if err != nil {
			return nil, fmt.Errorf("%w: parameter length: %v", ErrTransportParam, err)
		}
		params = params[n:]
		if uint64(len(params)) < plen {
			return nil, fmt.Errorf("%w: parameter value truncated", ErrTransportParam)
		}
		value := params[:plen]
		if pid == id {
			return append([]byte(nil), value...), nil
		}
		params = params[plen:]
	}
	return nil, nil
}

// VersionPolicy decides which negotiated versions the gateway accepts. The
// zero value is not usable; use DefaultVersionPolicy.
type VersionPolicy struct {
	// Allowed lists non-greasing versions permitted in a negotiation.
	Allowed     map[uint32]bool
	AllowDrafts bool // accept 0xff0000?? draft versions
}

// DefaultVersionPolicy allows QUIC v1 (RFC 9000) and v2 (RFC 9369) only;
// draft and unknown versions are rejected, preventing rollback attacks.
func DefaultVersionPolicy() *VersionPolicy {
	return &VersionPolicy{
		Allowed: map[uint32]bool{
			Version1: true,
			Version2: true,
		},
	}
}

// IsAllowed reports whether v is permitted by the policy. Greasing versions
// are always ignored (reported as allowed since they carry no semantics).
func (p *VersionPolicy) IsAllowed(v uint32) bool {
	if IsGreasingVersion(v) {
		return true
	}
	if IsDraftVersion(v) {
		return p.AllowDrafts
	}
	return p.Allowed[v]
}

// ValidateNegotiation applies RFC 9368 section 5.2 downgrade protection to a
// Version Negotiation packet using the version_information transport
// parameter observed on the authenticated original connection and the
// version the client intends to use next (chosen).
//
// It verifies that:
//   - the VN packet offers at least one non-greasing version;
//   - every non-greasing offered version is a version the authenticated
//     server actually supports (its Chosen or Available Versions), so a
//     forged VN cannot invent versions;
//   - chosen is actually offered by the VN packet;
//   - every offered version and chosen pass the local VersionPolicy, which
//     by default blocks weak draft versions.
//
// All failures wrap ErrVersionDowngrade.
func (p *VersionPolicy) ValidateNegotiation(vn *VersionNegotiationPacket, vi *VersionInformation, chosen uint32) error {
	if vn == nil || vi == nil {
		return fmt.Errorf("%w: nil negotiation or version_information", ErrVersionDowngrade)
	}
	offered := FilterGreasedVersions(vn.Versions)
	if len(offered) == 0 {
		return fmt.Errorf("%w: negotiation offers no usable version", ErrVersionDowngrade)
	}

	serverSupports := make(map[uint32]bool, len(vi.Others)+1)
	serverSupports[vi.Chosen] = true
	for _, v := range vi.Others {
		if !IsGreasingVersion(v) {
			serverSupports[v] = true
		}
	}

	offeredSet := make(map[uint32]bool, len(offered))
	for _, v := range offered {
		offeredSet[v] = true
		if !serverSupports[v] {
			return fmt.Errorf("%w: version 0x%08x not present in authenticated server version_information", ErrVersionDowngrade, v)
		}
		if !p.IsAllowed(v) {
			return fmt.Errorf("%w: disallowed (draft/weak) version 0x%08x offered", ErrVersionDowngrade, v)
		}
	}

	if IsGreasingVersion(chosen) || !offeredSet[chosen] {
		return fmt.Errorf("%w: selected version 0x%08x is not offered by the negotiation", ErrVersionDowngrade, chosen)
	}
	if !p.IsAllowed(chosen) {
		return fmt.Errorf("%w: selected version 0x%08x disallowed by local policy", ErrVersionDowngrade, chosen)
	}
	return nil
}

func appendU32(buf []byte, v uint32) []byte {
	return append(buf, byte(v>>24), byte(v>>16), byte(v>>8), byte(v))
}

func readU32(b []byte) uint32 {
	return uint32(b[0])<<24 | uint32(b[1])<<16 | uint32(b[2])<<8 | uint32(b[3])
}
