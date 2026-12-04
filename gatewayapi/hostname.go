package gatewayapi

import "strings"

// HostnameIntersectionResult is one compatible route/listener hostname pair.
type HostnameIntersectionResult struct {
	RouteHostname    string
	ListenerHostname string
	Intersection     string
	MatchType        string
}

// NormalizeHost lower-cases a hostname and removes a single trailing DNS dot.
func NormalizeHost(host string) string {
	normalized := strings.TrimSpace(strings.ToLower(host))
	return strings.TrimSuffix(normalized, ".")
}

func isWildcardHost(host string) bool {
	return strings.HasPrefix(host, "*.")
}

// WildcardMatches reports whether a strict single-label wildcard pattern such
// as *.example.com matches host. The wildcard label consumes exactly one DNS
// label: *.example.com matches api.example.com but not example.com or
// a.b.example.com.
func WildcardMatches(wildcardPattern, host string) bool {
	pattern := NormalizeHost(wildcardPattern)
	target := NormalizeHost(host)
	if !isWildcardHost(pattern) {
		return pattern == target
	}

	suffix := pattern[2:]
	if target == suffix || target == "" {
		return false
	}
	marker := "." + suffix
	if !strings.HasSuffix(target, marker) {
		return false
	}
	leftmost := strings.TrimSuffix(target, marker)
	return leftmost != "" && !strings.Contains(leftmost, ".")
}

// HostnameMatches reports whether pattern matches host. An empty pattern is
// treated as an unrestricted hostname matcher.
func HostnameMatches(pattern, host string) bool {
	normalizedPattern := NormalizeHost(pattern)
	if normalizedPattern == "" {
		return true
	}
	if isWildcardHost(normalizedPattern) {
		return WildcardMatches(normalizedPattern, host)
	}
	return normalizedPattern == NormalizeHost(host)
}

// HostnameIntersection returns a concrete hostname in the intersection of a
// route hostname and a listener hostname. Empty patterns represent an
// unrestricted side. Wildcard/wildcard intersections are supported only when
// their fixed suffixes are identical under the strict single-label rule.
func HostnameIntersection(routeHostname, listenerHostname string) (string, bool) {
	route := NormalizeHost(routeHostname)
	listener := NormalizeHost(listenerHostname)

	if route == "" {
		return listener, true
	}
	if listener == "" {
		return route, true
	}

	routeWildcard := isWildcardHost(route)
	listenerWildcard := isWildcardHost(listener)

	switch {
	case !routeWildcard && !listenerWildcard:
		return route, route == listener
	case routeWildcard && !listenerWildcard:
		if WildcardMatches(route, listener) {
			return listener, true
		}
	case !routeWildcard && listenerWildcard:
		if WildcardMatches(listener, route) {
			return route, true
		}
	case routeWildcard && listenerWildcard:
		if route == listener || route[2:] == listener[2:] {
			return route, true
		}
	}

	return "", false
}

func intersectRouteListenerHostnames(routeHostnames []string, listenerHostname string) []HostnameIntersectionResult {
	listener := NormalizeHost(listenerHostname)
	if len(routeHostnames) == 0 {
		if listener == "" {
			return []HostnameIntersectionResult{{
				ListenerHostname: listenerHostname,
				Intersection:     "*",
				MatchType:        "any",
			}}
		}
		return []HostnameIntersectionResult{{
			ListenerHostname: listenerHostname,
			Intersection:     listener,
			MatchType:        hostnameMatchType(listener),
		}}
	}

	seen := make(map[string]bool)
	var intersections []HostnameIntersectionResult
	for _, routeHostname := range routeHostnames {
		intersection, ok := HostnameIntersection(routeHostname, listener)
		if !ok {
			continue
		}
		key := NormalizeHost(routeHostname) + "|" + listener + "|" + intersection
		if seen[key] {
			continue
		}
		seen[key] = true
		intersections = append(intersections, HostnameIntersectionResult{
			RouteHostname:    routeHostname,
			ListenerHostname: listenerHostname,
			Intersection:     intersection,
			MatchType:        hostnameMatchType(intersection),
		})
	}
	return intersections
}

func hostnameMatchType(host string) string {
	if isWildcardHost(NormalizeHost(host)) {
		return "wildcard"
	}
	return "exact"
}

type hostnameRank struct {
	class  int
	labels int
	length int
}

func staticHostnameRank(pattern string) hostnameRank {
	normalized := NormalizeHost(pattern)
	if normalized == "" {
		return hostnameRank{}
	}
	if isWildcardHost(normalized) {
		suffix := normalized[2:]
		return hostnameRank{
			class:  1,
			labels: strings.Count(suffix, ".") + 1,
			length: len(suffix),
		}
	}
	return hostnameRank{
		class:  2,
		labels: strings.Count(normalized, ".") + 1,
		length: len(normalized),
	}
}

func matchingHostnameRank(pattern, host string) (hostnameRank, bool) {
	if NormalizeHost(pattern) == "" {
		return hostnameRank{}, true
	}
	if !HostnameMatches(pattern, host) {
		return hostnameRank{}, false
	}
	return staticHostnameRank(pattern), true
}

func bestHostnameRank(patterns []string, host string) (hostnameRank, bool) {
	if len(patterns) == 0 {
		return hostnameRank{}, true
	}

	var best hostnameRank
	found := false
	for _, pattern := range patterns {
		rank, ok := matchingHostnameRank(pattern, host)
		if !ok {
			continue
		}
		if !found || compareHostnameRank(rank, best) < 0 {
			best = rank
			found = true
		}
	}
	return best, found
}

// compareHostnameRank returns negative when a is more specific than b.
func compareHostnameRank(a, b hostnameRank) int {
	if result := compareDescending(a.class, b.class); result != 0 {
		return result
	}
	if result := compareDescending(a.labels, b.labels); result != 0 {
		return result
	}
	return compareDescending(a.length, b.length)
}
