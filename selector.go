package grllgr

// ComparePaths compares two BGP paths using the RFC 9494 depression gate and
// a deterministic subset of the BGP Best-Path criteria.
//
// The result follows the strings.Compare convention: it returns -1 when a is
// preferred, +1 when b is preferred, and 0 only when all comparison keys are
// equal. The LLGR_STALE gate is intentionally evaluated before Weight, Local
// Pref, and all ordinary attributes: every non-LLGR path is strictly better
// than an LLGR_STALE path, even when the LLGR path has a much higher Local
// Pref.
func ComparePaths(a, b Path) int {
	if comparison := compareBool(a.LLGRDepressed(), b.LLGRDepressed(), false); comparison != 0 {
		return comparison
	}
	if comparison := preferHigher(a.Weight, b.Weight); comparison != 0 {
		return comparison
	}
	if comparison := preferHigher(a.EffectiveLocalPref(), b.EffectiveLocalPref()); comparison != 0 {
		return comparison
	}
	if comparison := compareBool(a.LocalOrigin, b.LocalOrigin, true); comparison != 0 {
		return comparison
	}
	if comparison := preferLower(uint32(len(a.ASPath)), uint32(len(b.ASPath))); comparison != 0 {
		return comparison
	}
	if comparison := preferLower(uint32(a.Origin), uint32(b.Origin)); comparison != 0 {
		return comparison
	}
	if a.MED != nil && b.MED != nil && a.PeerAS == b.PeerAS {
		if comparison := preferLower(*a.MED, *b.MED); comparison != 0 {
			return comparison
		}
	}
	if comparison := compareBool(a.External, b.External, true); comparison != 0 {
		return comparison
	}
	if comparison := preferLower(a.IGPMetric, b.IGPMetric); comparison != 0 {
		return comparison
	}
	if !a.LearnedAt.Equal(b.LearnedAt) {
		if a.LearnedAt.Before(b.LearnedAt) {
			return -1
		}
		return 1
	}
	if comparison := preferLower(a.RouterID, b.RouterID); comparison != 0 {
		return comparison
	}
	if comparison := a.PeerAddress.Compare(b.PeerAddress); comparison != 0 {
		return comparison
	}
	if a.PeerID < b.PeerID {
		return -1
	}
	if a.PeerID > b.PeerID {
		return 1
	}
	return 0
}

// CompareRoutes compares routes through their effective paths so lifecycle
// LLGR state participates in RFC 9494 depression.
func CompareRoutes(a, b Route) int {
	return ComparePaths(a.EffectivePath(), b.EffectivePath())
}

// SelectBestPaths returns the preferred path from paths.
func SelectBestPaths(paths []Path) (Path, bool) {
	if len(paths) == 0 {
		return Path{}, false
	}
	best := paths[0]
	for _, candidate := range paths[1:] {
		if ComparePaths(candidate, best) < 0 {
			best = candidate
		}
	}
	return best, true
}

// SelectBestRoutes returns the preferred route from routes.
func SelectBestRoutes(routes []Route) (Route, bool) {
	if len(routes) == 0 {
		return Route{}, false
	}
	best := routes[0]
	for _, candidate := range routes[1:] {
		if CompareRoutes(candidate, best) < 0 {
			best = candidate
		}
	}
	return best, true
}

func preferHigher[T orderedNumeric](a, b T) int {
	switch {
	case a > b:
		return -1
	case a < b:
		return 1
	default:
		return 0
	}
}

func preferLower[T orderedNumeric](a, b T) int {
	switch {
	case a < b:
		return -1
	case a > b:
		return 1
	default:
		return 0
	}
}

func compareBool(a, b bool, preferred bool) int {
	if a == b {
		return 0
	}
	if a == preferred {
		return -1
	}
	return 1
}

type orderedNumeric interface {
	~uint8 | ~uint16 | ~uint32 | ~uint64 | ~int | ~int64
}
