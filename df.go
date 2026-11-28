package evpn

import (
	"encoding/binary"
	"fmt"
	"hash/fnv"
	"net/netip"
	"sort"
)

// DFAlgorithm selects the Designated Forwarder election algorithm.
type DFAlgorithm string

const (
	// DFAlgorithmHRW is rendezvous / Highest Random Weight hashing. Each
	// (ESI, VLAN, PE) tuple gets a stable weight and the highest weight wins.
	DFAlgorithmHRW DFAlgorithm = "hrw"
	// DFAlgorithmMod is the traditional modulo algorithm: with the candidate
	// list sorted by VTEP IP, the winner is candidates[vlan % len(candidates)].
	DFAlgorithmMod DFAlgorithm = "mod"

	// Short aliases.
	HRW = DFAlgorithmHRW
	Mod = DFAlgorithmMod
)

func (a DFAlgorithm) Valid() bool {
	switch a {
	case "", DFAlgorithmHRW, DFAlgorithmMod:
		return true
	default:
		return false
	}
}

func (a DFAlgorithm) canonical() DFAlgorithm {
	if a == "" {
		return DFAlgorithmHRW
	}
	return a
}

// HRWWeight computes the rendezvous-hash weight for a PE on an ESI/EVI. The
// hash is stable across processes and includes the ESI, Ethernet Tag, and the
// PE's originator IP.
func HRWWeight(esi ESI, vlan uint32, origin netip.Addr) uint64 {
	h := fnv.New64a()
	_, _ = h.Write(esi[:])
	var b [4]byte
	binary.BigEndian.PutUint32(b[:], vlan)
	_, _ = h.Write(b[:])
	origin = normalizeAddr(origin)
	if origin.Is4() {
		v4 := origin.As4()
		_, _ = h.Write(v4[:])
	} else if origin.IsValid() {
		v6 := origin.As16()
		_, _ = h.Write(v6[:])
	}
	return h.Sum64()
}

// ElectDF selects one Designated Forwarder from candidates for the given
// ESI and VLAN. Duplicate and invalid candidates are ignored. An empty
// candidate set returns ErrNoDFCandidates.
func ElectDF(esi ESI, vlan uint32, candidates []netip.Addr, algo DFAlgorithm) (netip.Addr, error) {
	list := SortedCandidates(candidates)
	if len(list) == 0 {
		return netip.Addr{}, fmt.Errorf("%w: esi=%s vlan=%d", ErrNoDFCandidates, esi, vlan)
	}
	switch algo.canonical() {
	case DFAlgorithmMod:
		return list[int(vlan%uint32(len(list)))], nil
	case DFAlgorithmHRW:
		best := list[0]
		bestWeight := HRWWeight(esi, vlan, best)
		for _, candidate := range list[1:] {
			w := HRWWeight(esi, vlan, candidate)
			if w > bestWeight || (w == bestWeight && candidate.Less(best)) {
				best, bestWeight = candidate, w
			}
		}
		return best, nil
	default:
		return netip.Addr{}, fmt.Errorf("evpn: unknown DF algorithm %q", algo)
	}
}

// SortedCandidates returns the de-duplicated, IP-sorted candidate list.
func SortedCandidates(candidates []netip.Addr) []netip.Addr {
	seen := make(map[netip.Addr]struct{}, len(candidates))
	out := make([]netip.Addr, 0, len(candidates))
	for _, candidate := range candidates {
		candidate = normalizeAddr(candidate)
		if !candidate.IsValid() {
			continue
		}
		if _, ok := seen[candidate]; ok {
			continue
		}
		seen[candidate] = struct{}{}
		out = append(out, candidate)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Less(out[j]) })
	return out
}
