package certmigration

import (
	"errors"
	"fmt"
	"sort"
)

func VerifyCoverage(spec *MigrationSpec, certificate *CoverageCertificate) error {
	if err := validateSpec(spec); err != nil {
		return err
	}
	if certificate == nil {
		return errors.New("coverage certificate is nil")
	}
	ev := newEvaluator(spec)

	expectedStates := reachableStates(spec.Updates)
	expectedClients := append([]FeatureMask(nil), spec.ClientPolicy.AllowedMasks...)
	sort.Slice(expectedClients, func(i, j int) bool { return expectedClients[i] < expectedClients[j] })
	if certificate.StateCount != uint32(len(expectedStates)) || certificate.ClientCount != uint32(len(expectedClients)) {
		return errors.New("coverage certificate dimensions do not match the specification")
	}
	if !equalStates(certificate.States, expectedStates) || !equalClients(certificate.Clients, expectedClients) {
		return errors.New("coverage certificate state or client enumeration does not match the specification")
	}
	if len(certificate.Targets) != len(spec.Targets) {
		return errors.New("coverage certificate target count does not match the specification")
	}

	targetByID := make(map[TargetID]Target, len(spec.Targets))
	for _, target := range spec.Targets {
		targetByID[target.ID] = target
	}
	totalPairs := uint32(len(expectedStates) * len(expectedClients))

	for index, targetCoverage := range certificate.Targets {
		target, exists := targetByID[targetCoverage.Target]
		if !exists {
			return fmt.Errorf("coverage target %q is not in the specification", targetCoverage.Target)
		}
		if spec.Targets[index].ID != target.ID {
			return errors.New("coverage targets are not deterministically ordered")
		}

		seenPairs := make(map[uint32]bool, totalPairs)
		for entryIndex, entry := range targetCoverage.Entries {
			if entry.PathID != uint32(entryIndex) {
				return errors.New("coverage path ids are not compressed and deterministic")
			}
			if err := verifyPath(spec, target, entry.Path); err != nil {
				return err
			}
			for _, pairRange := range entry.PairRanges {
				if pairRange.First > pairRange.Last || pairRange.Last >= totalPairs {
					return errors.New("coverage pair range is out of bounds")
				}
				for pair := pairRange.First; pair <= pairRange.Last; pair++ {
					if seenPairs[pair] {
						return errors.New("coverage pair range overlaps another range")
					}
					seenPairs[pair] = true

					stateIndex := pair / uint32(len(expectedClients))
					clientIndex := pair % uint32(len(expectedClients))
					state := expectedStates[stateIndex]
					client := expectedClients[clientIndex]
					if err := verifyPathForContext(ev, state, client, target, entry.Path); err != nil {
						return err
					}
				}
			}
		}
		if len(seenPairs) != int(totalPairs) {
			return fmt.Errorf("coverage for target %q is incomplete", target.ID)
		}
	}
	return nil
}

func VerifyFailure(spec *MigrationSpec, proof *FailureProof) error {
	if err := validateSpec(spec); err != nil {
		return err
	}
	if proof == nil {
		return errors.New("failure proof is nil")
	}

	ev := newEvaluator(spec)
	states := reachableStates(spec.Updates)
	if proof.StateIndex >= uint32(len(states)) || states[proof.StateIndex] != proof.State {
		return errors.New("failure proof state does not match the deterministic reachable-state enumeration")
	}

	clientLegal := false
	for _, client := range spec.ClientPolicy.AllowedMasks {
		if client == proof.Client {
			clientLegal = true
			break
		}
	}
	if !clientLegal {
		return errors.New("failure proof client is not a legal client")
	}

	targetLegal := false
	for _, target := range spec.Targets {
		if target == proof.Target {
			targetLegal = true
			break
		}
	}
	if !targetLegal {
		return errors.New("failure proof target is not in the specification")
	}

	if !equalAlgorithms(proof.AvailableAlgorithms, ev.algorithmsState[proof.State]) {
		return errors.New("failure proof algorithm set does not match the release state")
	}
	if !equalGroups(proof.ActiveAnchorGroups, ev.groupsByState[proof.State]) {
		return errors.New("failure proof active anchor groups do not match the release state")
	}

	active := ev.activeAnchors(proof.State, proof.Client)
	expectedActive := activeCertificateIDs(active)
	if !equalCertificateIDs(proof.ActiveAnchors, expectedActive) {
		return errors.New("failure proof active anchors do not match client and release state")
	}

	switch proof.Reason {
	case ReasonBannedAnchor:
		if !equalCertificateIDs(proof.BannedAnchors, ev.bannedAnchors(proof.State, proof.Client)) || len(proof.BannedAnchors) == 0 {
			return errors.New("banned anchor witness is invalid")
		}
		if proof.TruncatedSet != nil {
			return errors.New("banned anchor proof must not include a path truncation set")
		}
	case ReasonNoCompliantPath:
		if len(proof.BannedAnchors) != 0 {
			return errors.New("no-path proof must not report banned anchors")
		}
		if proof.TruncatedSet == nil {
			return errors.New("no-path proof requires a truncation set")
		}
		if err := verifyTruncationSet(ev, proof); err != nil {
			return err
		}
	default:
		return fmt.Errorf("unknown failure reason %q", proof.Reason)
	}
	return nil
}
