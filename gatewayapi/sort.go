package gatewayapi

import (
	"sort"
	"strings"
)

func candidateStaticRank(candidate *Candidate) Rank {
	rank := staticMatchRank(candidate.Match)
	var host hostnameRank
	foundHost := false
	for _, hostname := range candidate.Route.Spec.Hostnames {
		current := staticHostnameRank(hostname)
		if !foundHost || compareHostnameRank(current, host) < 0 {
			host = current
			foundHost = true
		}
	}
	rank.HostClass = host.class
	rank.HostLabels = host.labels
	rank.HostLength = host.length
	return rank
}

// CompareCandidateTie applies the required deterministic tie-break: resource
// creation time ascending, then namespace/name lexical order, then declaration
// indexes and listener key.
func CompareCandidateTie(a, b *Candidate) int {
	if !a.Route.CreatedAt.Equal(b.Route.CreatedAt) {
		if a.Route.CreatedAt.Before(b.Route.CreatedAt) {
			return -1
		}
		return 1
	}
	if result := strings.Compare(a.Route.Key().String(), b.Route.Key().String()); result != 0 {
		return result
	}
	if a.RuleIndex != b.RuleIndex {
		return compareInt(a.RuleIndex, b.RuleIndex)
	}
	if a.MatchIndex != b.MatchIndex {
		return compareInt(a.MatchIndex, b.MatchIndex)
	}
	if result := strings.Compare(a.Listener.String(), b.Listener.String()); result != 0 {
		return result
	}
	return compareInt(a.ID, b.ID)
}

func compareInt(a, b int) int {
	if a < b {
		return -1
	}
	if a > b {
		return 1
	}
	return 0
}

// SortCandidates sorts candidates by static specificity and deterministic tie.
// Request routing re-sorts only candidates that match the concrete request so
// hostname precision is evaluated against the actual Host header.
func SortCandidates(candidates []*Candidate) []*Candidate {
	sort.SliceStable(candidates, func(i, j int) bool {
		rankComparison := CompareRank(candidateStaticRank(candidates[i]), candidateStaticRank(candidates[j]))
		if rankComparison != 0 {
			return rankComparison < 0
		}
		return CompareCandidateTie(candidates[i], candidates[j]) < 0
	})
	return candidates
}
