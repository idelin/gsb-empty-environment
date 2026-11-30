package certmigration

import (
	"math/bits"
	"sort"
)

type activeAnchor struct {
	cert      Certificate
	groupID   GroupID
	banned    bool
	groupEdge Edge
}

type evaluator struct {
	spec            *MigrationSpec
	certByID        map[CertificateID]Certificate
	edgesBySubject  map[CertificateID][]Edge
	bannedKey       map[KeyID]bool
	initialSorted   []Algorithm
	activeByState   map[ReleaseState][]activeAnchor
	anchorsByState  map[ReleaseState][]CertificateID
	groupsByState   map[ReleaseState][]GroupID
	algorithmsState map[ReleaseState][]Algorithm
}

func newEvaluator(spec *MigrationSpec) *evaluator {
	ev := &evaluator{
		spec:            spec,
		certByID:        make(map[CertificateID]Certificate, len(spec.Certificates)),
		edgesBySubject:  make(map[CertificateID][]Edge),
		bannedKey:       make(map[KeyID]bool, len(spec.BannedKeys)),
		activeByState:   make(map[ReleaseState][]activeAnchor),
		anchorsByState:  make(map[ReleaseState][]CertificateID),
		groupsByState:   make(map[ReleaseState][]GroupID),
		algorithmsState: make(map[ReleaseState][]Algorithm),
	}
	for _, cert := range spec.Certificates {
		ev.certByID[cert.ID] = cert
	}
	for _, key := range spec.BannedKeys {
		ev.bannedKey[key] = true
	}
	ev.initialSorted = append([]Algorithm(nil), spec.InitialAlgorithms...)
	sortAlgorithms(ev.initialSorted)

	for _, edge := range spec.Edges {
		ev.edgesBySubject[edge.Subject] = append(ev.edgesBySubject[edge.Subject], edge)
	}
	for subject := range ev.edgesBySubject {
		sortEdges(ev.edgesBySubject[subject])
	}

	for _, state := range reachableStates(spec.Updates) {
		ev.buildState(state)
	}
	return ev
}

func reachableStates(updates []Update) []ReleaseState {
	count := len(updates)
	dependencies := make([]ReleaseState, count)
	for i, update := range updates {
		for _, dependencyID := range update.DependsOn {
			for j, candidate := range updates {
				if candidate.ID == dependencyID {
					dependencies[i] |= 1 << j
					break
				}
			}
		}
	}

	seen := map[ReleaseState]bool{0: true}
	queue := []ReleaseState{0}
	for len(queue) > 0 {
		state := queue[0]
		queue = queue[1:]
		for i := 0; i < count; i++ {
			bit := ReleaseState(1 << i)
			if state&bit != 0 || state&dependencies[i] != dependencies[i] {
				continue
			}
			next := state | bit
			if !seen[next] {
				seen[next] = true
				queue = append(queue, next)
			}
		}
	}

	states := make([]ReleaseState, 0, len(seen))
	for state := range seen {
		states = append(states, state)
	}
	sort.Slice(states, func(i, j int) bool {
		left, right := states[i], states[j]
		leftCount, rightCount := bits.OnesCount16(uint16(left)), bits.OnesCount16(uint16(right))
		if leftCount != rightCount {
			return leftCount < rightCount
		}
		return left < right
	})
	return states
}

func (ev *evaluator) buildState(state ReleaseState) {
	updateIncluded := make(map[UpdateID]bool, len(ev.spec.Updates))
	for i, update := range ev.spec.Updates {
		if state&(1<<i) != 0 {
			updateIncluded[update.ID] = true
		}
	}

	available := append([]Algorithm(nil), ev.initialSorted...)
	for _, update := range ev.spec.Updates {
		if !updateIncluded[update.ID] {
			continue
		}
		retired := make(map[Algorithm]bool, len(update.RetireAlgorithms))
		for _, algorithm := range update.RetireAlgorithms {
			retired[algorithm] = true
		}
		filtered := available[:0]
		for _, algorithm := range available {
			if !retired[algorithm] {
				filtered = append(filtered, algorithm)
			}
		}
		available = filtered
	}
	ev.algorithmsState[state] = available

	var active []activeAnchor
	var anchorIDs []CertificateID
	var groupIDs []GroupID
	for _, group := range ev.spec.AnchorGroups {
		if group.IntroducedBy != "" && !updateIncluded[group.IntroducedBy] {
			continue
		}
		if group.RetiredBy != "" && updateIncluded[group.RetiredBy] {
			continue
		}
		groupIDs = append(groupIDs, group.ID)
		for _, anchorID := range group.Anchors {
			cert := ev.certByID[anchorID]
			active = append(active, activeAnchor{
				cert:      cert,
				groupID:   group.ID,
				banned:    ev.bannedKey[cert.KeyID],
				groupEdge: Edge{RequiredFeatures: group.RequiredFeatures, ForbiddenFeatures: group.ForbiddenFeatures},
			})
			anchorIDs = append(anchorIDs, anchorID)
		}
	}
	sortActiveAnchors(active)
	sortGroupIDs(groupIDs)
	sortCertificateIDs(anchorIDs)
	ev.activeByState[state] = active
	ev.anchorsByState[state] = uniqueCertificateIDs(anchorIDs)
	ev.groupsByState[state] = groupIDs
}

func (ev *evaluator) activeAnchors(state ReleaseState, client FeatureMask) []activeAnchor {
	anchors := ev.activeByState[state]
	filtered := make([]activeAnchor, 0, len(anchors))
	for _, anchor := range anchors {
		if featuresCompatible(anchor.groupEdge.RequiredFeatures, anchor.groupEdge.ForbiddenFeatures, client) {
			filtered = append(filtered, anchor)
		}
	}
	return filtered
}

func (ev *evaluator) bannedAnchors(state ReleaseState, client FeatureMask) []CertificateID {
	var banned []CertificateID
	for _, anchor := range ev.activeAnchors(state, client) {
		if anchor.banned {
			banned = append(banned, anchor.cert.ID)
		}
	}
	sortCertificateIDs(banned)
	return uniqueCertificateIDs(banned)
}

func sortEdges(edges []Edge) {
	sort.Slice(edges, func(i, j int) bool {
		if edges[i].Issuer != edges[j].Issuer {
			return edges[i].Issuer < edges[j].Issuer
		}
		if edges[i].Algorithm != edges[j].Algorithm {
			return edges[i].Algorithm < edges[j].Algorithm
		}
		if edges[i].RequiredFeatures != edges[j].RequiredFeatures {
			return edges[i].RequiredFeatures < edges[j].RequiredFeatures
		}
		return edges[i].ForbiddenFeatures < edges[j].ForbiddenFeatures
	})
}

func sortAlgorithms(algorithms []Algorithm) {
	sort.Slice(algorithms, func(i, j int) bool { return algorithms[i] < algorithms[j] })
}

func sortCertificateIDs(ids []CertificateID) {
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
}

func sortGroupIDs(ids []GroupID) {
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
}

func uniqueCertificateIDs(ids []CertificateID) []CertificateID {
	if len(ids) == 0 {
		return nil
	}
	result := ids[:1]
	for _, id := range ids[1:] {
		if id != result[len(result)-1] {
			result = append(result, id)
		}
	}
	return result
}

func sortActiveAnchors(anchors []activeAnchor) {
	sort.Slice(anchors, func(i, j int) bool {
		if anchors[i].cert.ID != anchors[j].cert.ID {
			return anchors[i].cert.ID < anchors[j].cert.ID
		}
		return anchors[i].groupID < anchors[j].groupID
	})
}
