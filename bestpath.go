package bgp

import (
	"errors"
	"fmt"
	"net/netip"
	"sort"
	"strconv"
	"strings"
)

const (
	// DefaultLocalPref is the LOCAL_PREF value assumed when the attribute is
	// absent from an iBGP path.
	DefaultLocalPref uint32 = 100
)

var (
	// ErrNoPaths indicates that best-path selection received no candidates.
	ErrNoPaths = errors.New("bgp: no paths")
	// ErrPrefixMismatch indicates that candidates for different prefixes were
	// passed to one best-path selection.
	ErrPrefixMismatch = errors.New("bgp: paths have different prefixes")
)

// Path is the normalized information used by the best-path engine. ASPath
// must already be the effective, merged path. LocalPref should normally be set
// to DefaultLocalPref when the attribute is absent.
type Path struct {
	Prefix       netip.Prefix
	PathID       uint32
	PeerIP       netip.Addr
	PeerAS       uint32
	NextHop      netip.Addr
	LocalPref    uint32
	MED          uint32
	ASPath       ASPath
	Origin       uint8
	EBGP         bool
	IGPMetric    uint32
	ClusterList  []netip.Addr
	OriginatorID netip.Addr
	RouterID     netip.Addr
	Attributes   []PathAttribute
}

// PeerInfo supplies session-local metadata that is not carried in UPDATE.
type PeerInfo struct {
	Address   netip.Addr
	AS        uint32
	LocalAS   uint32
	EBGP      bool
	RouterID  netip.Addr
	IGPMetric uint32
}

// BuildPath parses and normalizes attributes for a route received from peer.
func BuildPath(prefix netip.Prefix, pathID uint32, attrs []PathAttribute, peer PeerInfo) (*Path, error) {
	parsed, err := MergeAS4Attributes(attrs, peer.LocalAS)
	if err != nil {
		return nil, err
	}

	path := &Path{
		Prefix:       prefix,
		PathID:       pathID,
		PeerIP:       peer.Address,
		PeerAS:       peer.AS,
		LocalPref:    DefaultLocalPref,
		ASPath:       parsed.ASPath.Clone(),
		EBGP:         peer.EBGP,
		IGPMetric:    peer.IGPMetric,
		ClusterList:  append([]netip.Addr(nil), parsed.ClusterList...),
		OriginatorID: parsed.OriginatorID,
		RouterID:     peer.RouterID,
		Attributes:   clonePathAttributes(attrs),
	}
	if parsed.HasLocalPref {
		path.LocalPref = parsed.LocalPref
	}
	if parsed.HasMED {
		path.MED = parsed.MED
	}
	if parsed.HasOrigin {
		path.Origin = parsed.Origin
	}
	if parsed.HasNextHop {
		path.NextHop = parsed.NextHop
	}
	return path, nil
}

// BestPathOptions controls best-path selection.
type BestPathOptions struct {
	// AlwaysCompareMED compares MED across all neighboring ASes. When false,
	// MED is compared only inside each group sharing the same first-hop AS.
	AlwaysCompareMED bool
}

// BestPathConfig is an alias for BestPathOptions.
type BestPathConfig = BestPathOptions

// SelectBest chooses one path deterministically. The comparison sequence is:
// MED, LOCAL_PREF, effective AS-path length, ORIGIN, eBGP over iBGP, IGP
// metric, CLUSTER_LIST length, originator/router ID, peer IP, and finally
// PathID as a stable ADD-PATH tie-breaker.
//
// When AlwaysCompareMED is false, MED is first filtered independently within
// each first-hop-AS group. No pairwise, order-dependent MED comparison is
// performed across groups, so permutations of the input cannot change the
// winner through a non-transitive cycle.
func SelectBest(paths []*Path, opts BestPathOptions) (*Path, error) {
	candidates := make([]*Path, 0, len(paths))
	var prefix netip.Prefix
	prefixSet := false
	for i, path := range paths {
		if path == nil {
			return nil, fmt.Errorf("%w: nil path at index %d", ErrNoPaths, i)
		}
		if path.Prefix.IsValid() {
			if prefixSet && path.Prefix != prefix {
				return nil, fmt.Errorf("%w: %s and %s", ErrPrefixMismatch, prefix, path.Prefix)
			}
			prefix, prefixSet = path.Prefix, true
		}
		candidates = append(candidates, path)
	}
	if len(candidates) == 0 {
		return nil, ErrNoPaths
	}

	if opts.AlwaysCompareMED {
		candidates = keepMinMED(candidates)
	} else {
		candidates = keepMinMEDPerGroup(candidates)
	}
	candidates = keepMaxLocalPref(candidates)
	candidates = keepMinASPathLength(candidates)
	candidates = keepMinOrigin(candidates)
	candidates = keepEBGP(candidates)
	candidates = keepMinIGP(candidates)
	candidates = keepMinClusterList(candidates)
	candidates = keepMinRouterID(candidates)
	candidates = keepMinPeerIP(candidates)
	return keepMinPathID(candidates), nil
}

// BestPath is a functional alias for SelectBest.
func BestPath(paths []*Path, opts BestPathOptions) (*Path, error) {
	return SelectBest(paths, opts)
}

// NeighborAS returns the first-hop AS used for MED grouping.
func (p *Path) NeighborAS() (uint32, bool) {
	if p == nil {
		return 0, false
	}
	if asn, ok := p.ASPath.FirstAS(); ok {
		return asn, true
	}
	if p.PeerAS != 0 {
		return p.PeerAS, true
	}
	return 0, false
}

func keepMinMED(paths []*Path) []*Path {
	minimum := paths[0].MED
	for _, path := range paths[1:] {
		if path.MED < minimum {
			minimum = path.MED
		}
	}
	return filterPaths(paths, func(path *Path) bool { return path.MED == minimum })
}

func keepMinMEDPerGroup(paths []*Path) []*Path {
	groupMinimum := make(map[string]uint32, len(paths))
	for _, path := range paths {
		group := medGroupKey(path)
		minimum, exists := groupMinimum[group]
		if !exists || path.MED < minimum {
			groupMinimum[group] = path.MED
		}
	}
	return filterPaths(paths, func(path *Path) bool {
		return path.MED == groupMinimum[medGroupKey(path)]
	})
}

func medGroupKey(path *Path) string {
	for _, segment := range path.ASPath {
		if segment.Type == ASConfedSequence || segment.Type == ASConfedSet || len(segment.ASNs) == 0 {
			continue
		}
		if segment.Type == ASSequence {
			return "seq:" + strconv.FormatUint(uint64(segment.ASNs[0]), 10)
		}
		asns := append([]uint32(nil), segment.ASNs...)
		sort.Slice(asns, func(i, j int) bool { return asns[i] < asns[j] })
		var builder strings.Builder
		builder.WriteString("set:")
		for i, asn := range asns {
			if i > 0 {
				builder.WriteByte(',')
			}
			builder.WriteString(strconv.FormatUint(uint64(asn), 10))
		}
		return builder.String()
	}
	if path.PeerAS != 0 {
		return "peer-as:" + strconv.FormatUint(uint64(path.PeerAS), 10)
	}
	if path.PeerIP.IsValid() {
		return "peer-ip:" + path.PeerIP.String()
	}
	return "unknown"
}

func keepMaxLocalPref(paths []*Path) []*Path {
	maximum := paths[0].LocalPref
	for _, path := range paths[1:] {
		if path.LocalPref > maximum {
			maximum = path.LocalPref
		}
	}
	return filterPaths(paths, func(path *Path) bool { return path.LocalPref == maximum })
}

func keepMinASPathLength(paths []*Path) []*Path {
	minimum := paths[0].ASPath.Length()
	for _, path := range paths[1:] {
		if length := path.ASPath.Length(); length < minimum {
			minimum = length
		}
	}
	return filterPaths(paths, func(path *Path) bool { return path.ASPath.Length() == minimum })
}

func keepMinOrigin(paths []*Path) []*Path {
	minimum := paths[0].Origin
	for _, path := range paths[1:] {
		if path.Origin < minimum {
			minimum = path.Origin
		}
	}
	return filterPaths(paths, func(path *Path) bool { return path.Origin == minimum })
}

func keepEBGP(paths []*Path) []*Path {
	for _, path := range paths {
		if path.EBGP {
			return filterPaths(paths, func(path *Path) bool { return path.EBGP })
		}
	}
	return paths
}

func keepMinIGP(paths []*Path) []*Path {
	minimum := paths[0].IGPMetric
	for _, path := range paths[1:] {
		if path.IGPMetric < minimum {
			minimum = path.IGPMetric
		}
	}
	return filterPaths(paths, func(path *Path) bool { return path.IGPMetric == minimum })
}

func keepMinClusterList(paths []*Path) []*Path {
	minimum := len(paths[0].ClusterList)
	for _, path := range paths[1:] {
		if length := len(path.ClusterList); length < minimum {
			minimum = length
		}
	}
	return filterPaths(paths, func(path *Path) bool { return len(path.ClusterList) == minimum })
}

func keepMinRouterID(paths []*Path) []*Path {
	best := effectiveRouterID(paths[0])
	for _, path := range paths[1:] {
		if compareLowestAddr(effectiveRouterID(path), best) < 0 {
			best = effectiveRouterID(path)
		}
	}
	return filterPaths(paths, func(path *Path) bool {
		return compareLowestAddr(effectiveRouterID(path), best) == 0
	})
}

func keepMinPeerIP(paths []*Path) []*Path {
	best := paths[0].PeerIP
	for _, path := range paths[1:] {
		if compareLowestAddr(path.PeerIP, best) < 0 {
			best = path.PeerIP
		}
	}
	return filterPaths(paths, func(path *Path) bool {
		return compareLowestAddr(path.PeerIP, best) == 0
	})
}

func keepMinPathID(paths []*Path) *Path {
	best := paths[0]
	for _, path := range paths[1:] {
		if path.PathID < best.PathID {
			best = path
		}
	}
	return best
}

func effectiveRouterID(path *Path) netip.Addr {
	if path.OriginatorID.IsValid() && !path.OriginatorID.IsUnspecified() {
		return path.OriginatorID
	}
	return path.RouterID
}

func compareLowestAddr(a, b netip.Addr) int {
	aValid := a.IsValid() && !a.IsUnspecified()
	bValid := b.IsValid() && !b.IsUnspecified()
	switch {
	case aValid && !bValid:
		return -1
	case !aValid && bValid:
		return 1
	case !aValid && !bValid:
		return 0
	default:
		return a.Compare(b)
	}
}

func filterPaths(paths []*Path, keep func(*Path) bool) []*Path {
	out := make([]*Path, 0, len(paths))
	for _, path := range paths {
		if keep(path) {
			out = append(out, path)
		}
	}
	return out
}

func clonePathAttributes(attrs []PathAttribute) []PathAttribute {
	out := make([]PathAttribute, len(attrs))
	for i, attr := range attrs {
		out[i] = PathAttribute{
			Flags:    attr.Flags,
			TypeCode: attr.TypeCode,
			Value:    append([]byte(nil), attr.Value...),
		}
	}
	return out
}
