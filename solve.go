package certmigration

import (
	"fmt"
	"sort"
	"strings"
)

type pairResult struct {
	path []PathEdge
}

func Evaluate(spec *MigrationSpec, options Options) (*Report, error) {
	if err := validateSpec(spec); err != nil {
		return &Report{Status: StatusInvalidSpec}, err
	}

	ev := newEvaluator(spec)
	states := reachableStates(spec.Updates)
	clients := append([]FeatureMask(nil), spec.ClientPolicy.AllowedMasks...)
	sort.Slice(clients, func(i, j int) bool { return clients[i] < clients[j] })
	targets := append([]Target(nil), spec.Targets...)
	sort.Slice(targets, func(i, j int) bool { return targets[i].ID < targets[j].ID })

	report := &Report{
		Status:  StatusSuccess,
		States:  states,
		Clients: clients,
	}

	budget := options.Budget.MaxTransitions
	results := make(map[TargetID]map[uint32]pairResult, len(targets))
	for _, target := range targets {
		results[target.ID] = make(map[uint32]pairResult, len(states)*len(clients))
	}

	for stateIndex, state := range states {
		for clientIndex, client := range clients {
			active := ev.activeAnchors(state, client)
			available := ev.algorithmsState[state]
			banned := ev.bannedAnchors(state, client)
			pairIndex := uint32(stateIndex*len(clients) + clientIndex)

			for _, target := range targets {
				report.Transitions++
				if budget > 0 && report.Transitions > budget {
					report.Status = StatusBudgetExceeded
					return report, fmt.Errorf("transition budget of %d exhausted", budget)
				}

				if len(banned) > 0 {
					report.Status = StatusFailed
					report.Failure = &FailureProof{
						Reason:              ReasonBannedAnchor,
						StateIndex:          uint32(stateIndex),
						State:               state,
						Client:              client,
						Target:              target,
						AvailableAlgorithms: append([]Algorithm(nil), available...),
						ActiveAnchorGroups:  ev.groupsByState[state],
						ActiveAnchors:       activeCertificateIDs(active),
						BannedAnchors:       banned,
					}
					return report, nil
				}

				path, truncated := findCompliantPath(ev, target, state, client, active, available)
				if path == nil {
					report.Status = StatusFailed
					report.Failure = &FailureProof{
						Reason:              ReasonNoCompliantPath,
						StateIndex:          uint32(stateIndex),
						State:               state,
						Client:              client,
						Target:              target,
						AvailableAlgorithms: append([]Algorithm(nil), available...),
						ActiveAnchorGroups:  ev.groupsByState[state],
						ActiveAnchors:       activeCertificateIDs(active),
						TruncatedSet:        truncated,
					}
					return report, nil
				}
				results[target.ID][pairIndex] = pairResult{path: path}
			}
		}
	}

	report.Coverage = buildCoverageCertificate(states, clients, targets, results)
	return report, nil
}

func buildCoverageCertificate(states []ReleaseState, clients []FeatureMask, targets []Target, results map[TargetID]map[uint32]pairResult) *CoverageCertificate {
	certificate := &CoverageCertificate{
		StateCount:  uint32(len(states)),
		ClientCount: uint32(len(clients)),
		States:      append([]ReleaseState(nil), states...),
		Clients:     append([]FeatureMask(nil), clients...),
	}

	for _, target := range targets {
		pathIDs := make(map[string]uint32)
		pathByID := make(map[uint32][]PathEdge)
		var entries []CoverageEntry

		for pairIndex := uint32(0); pairIndex < uint32(len(states)*len(clients)); pairIndex++ {
			path := results[target.ID][pairIndex].path
			key := pathKey(path)
			pathID, exists := pathIDs[key]
			if !exists {
				pathID = uint32(len(pathIDs))
				pathIDs[key] = pathID
				pathByID[pathID] = path
			}

			if len(entries) > 0 && entries[len(entries)-1].PathID == pathID {
				last := &entries[len(entries)-1].PairRanges[len(entries[len(entries)-1].PairRanges)-1]
				if pairIndex == last.Last+1 {
					last.Last = pairIndex
					continue
				}
			}
			entries = append(entries, CoverageEntry{
				PathID:     pathID,
				PairRanges: []IndexRange{{First: pairIndex, Last: pairIndex}},
			})
		}

		for index := range entries {
			entries[index].Path = pathByID[entries[index].PathID]
		}
		certificate.Targets = append(certificate.Targets, TargetCoverage{
			Target:  target.ID,
			Entries: entries,
		})
	}
	return certificate
}

func pathKey(path []PathEdge) string {
	parts := make([]string, len(path))
	for i, edge := range path {
		parts[i] = fmt.Sprintf("%s<-%s:%s", edge.Subject, edge.Issuer, edge.Algorithm)
	}
	return strings.Join(parts, "|")
}

func activeCertificateIDs(anchors []activeAnchor) []CertificateID {
	ids := make([]CertificateID, 0, len(anchors))
	for _, anchor := range anchors {
		ids = append(ids, anchor.cert.ID)
	}
	sortCertificateIDs(ids)
	return uniqueCertificateIDs(ids)
}
