package ice

import (
	"fmt"
	"hash/fnv"
	"net"
	"strconv"
	"strings"
)

// CandidateType is the RFC 8445 candidate type.
type CandidateType string

const (
	CandidateHost            CandidateType = "host"
	CandidateServerReflexive CandidateType = "srflx"
	CandidatePeerReflexive   CandidateType = "prflx"
	CandidateRelayed         CandidateType = "relay"
)

// RFC 8445 type preferences.
const (
	TypePreferenceHost            uint32 = 126
	TypePreferenceServerReflexive uint32 = 110
	TypePreferencePeerReflexive   uint32 = 100
	TypePreferenceRelayed         uint32 = 0
)

// Endpoint is a transport-independent IP endpoint.
type Endpoint struct {
	Network string
	Address string
	Port    int
}

func (e Endpoint) String() string {
	if e.Port <= 0 {
		return e.Address
	}
	return net.JoinHostPort(e.Address, strconv.Itoa(e.Port))
}

// ParseEndpoint parses an IPv4/IPv6 host:port endpoint.
func ParseEndpoint(value string) (Endpoint, error) {
	host, portText, err := net.SplitHostPort(value)
	if err != nil {
		return Endpoint{}, err
	}
	port, err := strconv.Atoi(portText)
	if err != nil || port < 1 || port > 65535 {
		return Endpoint{}, fmt.Errorf("ice: invalid endpoint port in %q", value)
	}
	return Endpoint{Network: "udp", Address: strings.Trim(host, "[]"), Port: port}, nil
}

// Equal reports whether two endpoints identify the same IP and port.
func (e Endpoint) Equal(other Endpoint) bool {
	return e.Address == other.Address && e.Port == other.Port &&
		(e.Network == "" || other.Network == "" || strings.EqualFold(e.Network, other.Network))
}

func endpointKey(e Endpoint) string {
	network := strings.ToLower(e.Network)
	if network == "" {
		network = "udp"
	}
	return network + "|" + e.Address + "|" + strconv.Itoa(e.Port)
}

// Candidate is one local or remote ICE candidate. Priority is the canonical
// RFC 8445 candidate priority when produced by NewCandidate.
type Candidate struct {
	ID              string
	Foundation      string
	StreamID        string
	ComponentID     int
	Type            CandidateType
	Network         string
	Address         string
	Port            int
	TypePreference  uint32
	LocalPreference uint32
	Priority        uint32
	RelatedAddress  string
	RelatedPort     int
}

// Endpoint returns the candidate's transport endpoint.
func (c Candidate) Endpoint() Endpoint {
	network := c.Network
	if network == "" {
		network = "udp"
	}
	return Endpoint{Network: network, Address: c.Address, Port: c.Port}
}

// DefaultTypePreference returns the RFC 8445 type preference.
func DefaultTypePreference(candidateType CandidateType) uint32 {
	switch candidateType {
	case CandidateHost:
		return TypePreferenceHost
	case CandidateServerReflexive:
		return TypePreferenceServerReflexive
	case CandidatePeerReflexive:
		return TypePreferencePeerReflexive
	case CandidateRelayed:
		return TypePreferenceRelayed
	default:
		return 0
	}
}

// CandidatePriority implements:
//
//	priority = 2^24*type_pref + 2^8*local_pref + (256-component_id)
func CandidatePriority(typePreference, localPreference uint32, componentID int) uint32 {
	component := componentID
	if component < 1 {
		component = 1
	}
	if component > 256 {
		component = 256
	}
	return uint32(uint64(typePreference)<<24 + uint64(localPreference)<<8 + uint64(256-component))
}

// ComputePriority calculates the priority from the candidate's preferences.
func (c Candidate) ComputePriority() uint32 {
	typePreference := c.TypePreference
	if typePreference == 0 && c.Type != CandidateRelayed {
		typePreference = DefaultTypePreference(c.Type)
	}
	return CandidatePriority(typePreference, c.LocalPreference, c.ComponentID)
}

// NewCandidate builds a normalized candidate and computes its priority.
func NewCandidate(foundation, streamID string, componentID int, candidateType CandidateType, address string, port int, localPreference uint32) Candidate {
	candidate := Candidate{
		Foundation:      foundation,
		StreamID:        streamID,
		ComponentID:     componentID,
		Type:            candidateType,
		Network:         "udp",
		Address:         address,
		Port:            port,
		TypePreference:  DefaultTypePreference(candidateType),
		LocalPreference: localPreference,
	}
	candidate.Priority = CandidatePriority(candidate.TypePreference, localPreference, componentID)
	return candidate
}

func normalizeCandidate(candidate Candidate, defaultStream string) (Candidate, error) {
	candidate.Foundation = strings.TrimSpace(candidate.Foundation)
	candidate.StreamID = strings.TrimSpace(candidate.StreamID)
	candidate.Address = strings.TrimSpace(candidate.Address)
	candidate.Network = strings.ToLower(strings.TrimSpace(candidate.Network))
	if candidate.Network == "" {
		candidate.Network = "udp"
	}
	if candidate.StreamID == "" {
		candidate.StreamID = defaultStream
	}
	if candidate.StreamID == "" {
		candidate.StreamID = "default"
	}
	if candidate.ComponentID == 0 {
		candidate.ComponentID = 1
	}
	if candidate.ComponentID < 1 || candidate.ComponentID > 256 {
		return Candidate{}, fmt.Errorf("ice: component id %d is outside 1..256", candidate.ComponentID)
	}
	if candidate.Type == "" {
		return Candidate{}, fmt.Errorf("ice: candidate type is required")
	}
	if DefaultTypePreference(candidate.Type) == 0 && candidate.Type != CandidateRelayed {
		return Candidate{}, fmt.Errorf("ice: unknown candidate type %q", candidate.Type)
	}
	if net.ParseIP(candidate.Address) == nil {
		return Candidate{}, fmt.Errorf("ice: candidate address %q is not an IP literal", candidate.Address)
	}
	if candidate.Port < 1 || candidate.Port > 65535 {
		return Candidate{}, fmt.Errorf("ice: candidate port %d is invalid", candidate.Port)
	}
	if candidate.TypePreference == 0 {
		candidate.TypePreference = DefaultTypePreference(candidate.Type)
	}
	if candidate.Priority == 0 {
		if candidate.LocalPreference == 0 {
			candidate.LocalPreference = 65535
		}
		candidate.Priority = CandidatePriority(candidate.TypePreference, candidate.LocalPreference, candidate.ComponentID)
	}
	if candidate.Foundation == "" {
		h := fnv.New64a()
		_, _ = h.Write([]byte(endpointKey(candidate.Endpoint()) + "|" + string(candidate.Type)))
		candidate.Foundation = fmt.Sprintf("auto-%x", h.Sum64())
	}
	return candidate, nil
}

func normalizeCandidates(candidates []Candidate, defaultStream string) ([]Candidate, error) {
	normalized := make([]Candidate, 0, len(candidates))
	for _, candidate := range candidates {
		nc, err := normalizeCandidate(candidate, defaultStream)
		if err != nil {
			return nil, err
		}
		normalized = append(normalized, nc)
	}
	return normalized, nil
}

// DeduplicateCandidates removes redundant candidates with the same stream,
// component, transport, type, address and port. The first occurrence is kept.
func DeduplicateCandidates(candidates []Candidate) []Candidate {
	seen := make(map[string]struct{}, len(candidates))
	result := make([]Candidate, 0, len(candidates))
	for _, candidate := range candidates {
		key := strings.ToLower(candidate.StreamID) + "|" +
			strconv.Itoa(candidate.ComponentID) + "|" +
			strings.ToLower(candidate.Network) + "|" +
			string(candidate.Type) + "|" +
			candidate.Address + "|" +
			strconv.Itoa(candidate.Port)
		if _, ok := seen[key]; ok {
			continue
		}
		seen[key] = struct{}{}
		result = append(result, candidate)
	}
	return result
}
