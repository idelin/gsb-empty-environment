package xdsdelta

import (
	"fmt"
	"sort"
	"time"
)

type resourceDecision struct {
	Include bool
	Kind    ChangeKind
}

func planConnectionLocked(
	connection *Connection,
	batchID uint64,
	policy BackoffPolicy,
	now time.Time,
	snapshot GraphSnapshot,
) (*Batch, error) {
	if len(connection.subs) == 0 {
		return nil, nil
	}

	requestedSet := make(map[Ref]struct{})
	for _, typ := range allResourceTypes {
		subscription := connection.subs[typ]
		if subscription == nil {
			continue
		}
		for _, ref := range subscription.requestedRefs(snapshot) {
			requestedSet[ref] = struct{}{}
		}
	}
	for typ, subscription := range connection.subs {
		if supportedTypeOrder(typ) {
			continue
		}
		for _, ref := range subscription.requestedRefs(snapshot) {
			requestedSet[ref] = struct{}{}
		}
	}

	requested := make([]Ref, 0, len(requestedSet))
	for ref := range requestedSet {
		requested = append(requested, ref)
	}
	sortRefs(requested)

	report := snapshot.CheckIntegrity(requested)
	if !report.Ready {
		blocked := report
		connection.lastBlocked = &blocked
		return nil, &IntegrityError{Report: report}
	}
	connection.lastBlocked = nil

	target := make(map[Ref]Resource, len(report.Closure))
	for _, ref := range report.Closure {
		target[ref] = snapshot.Resources[ref]
	}

	var responses []*DeltaResponse
	for _, typ := range allResourceTypes {
		if connection.currentNonce[typ] != "" {
			continue
		}

		removedNames := planRemovalsLocked(connection, typ, target, policy, now)

		targetNames := make([]string, 0)
		for ref := range target {
			if ref.Type == typ {
				targetNames = append(targetNames, ref.Name)
			}
		}
		sort.Strings(targetNames)

		var resources []Resource
		var added []string
		var updated []string
		recordResources := make(map[string]string)

		for _, name := range targetNames {
			ref := Ref{Type: typ, Name: name}
			resource := target[ref]
			forced := connection.forceWildcard[typ] || hasForcedName(connection.forceNames[typ], name)
			decision := evaluateResource(connection, resource, snapshot, now, policy, forced)
			if !decision.Include {
				continue
			}

			resources = append(resources, resource.Clone())
			if decision.Kind == ChangeAdded {
				added = append(added, name)
			} else {
				updated = append(updated, name)
			}
			recordResources[name] = resource.Version

			state := connection.ensureState(ref)
			state.SentVersion = resource.Version
			state.SentConfigFP = ConfigFingerprint(resource)
			state.SentClosureFP = ClosureFingerprint(ref, snapshot)
			state.LastSentAt = now
			state.RemovalPending = false
		}

		if len(resources) == 0 && len(removedNames) == 0 {
			continue
		}

		connection.nextNonce++
		nonce := fmt.Sprintf("%s-nonce-%d", connection.ID, connection.nextNonce)
		response := &DeltaResponse{
			Type:             typ,
			Nonce:            nonce,
			BatchID:          batchID,
			Resources:        resources,
			RemovedResources: append([]string(nil), removedNames...),
			Changes: ChangeSet{
				Added:   added,
				Updated: updated,
				Removed: append([]string(nil), removedNames...),
			},
		}
		record := &NonceRecord{
			Nonce:            nonce,
			Type:             typ,
			BatchID:          batchID,
			Status:           NoncePending,
			SentAt:           now,
			Resources:        recordResources,
			RemovedResources: append([]string(nil), removedNames...),
		}
		connection.nonces = append(connection.nonces, record)
		connection.currentNonce[typ] = nonce
		responses = append(responses, response)

		connection.forceWildcard[typ] = false
		delete(connection.forceNames, typ)
	}

	if len(responses) == 0 {
		return nil, nil
	}
	return &Batch{
		ID:           batchID,
		ConnectionID: connection.ID,
		NodeID:       connection.NodeID,
		CreatedAt:    now,
		Responses:    responses,
	}, nil
}

func planRemovalsLocked(
	connection *Connection,
	typ ResourceType,
	target map[Ref]Resource,
	policy BackoffPolicy,
	now time.Time,
) []string {
	var known []Ref
	for ref, state := range connection.states {
		if ref.Type != typ {
			continue
		}
		if state.SentVersion == "" && state.AckedVersion == "" && !state.RemovalPending && !state.RemovalFailed {
			continue
		}
		known = append(known, ref)
	}
	sortRefs(known)

	removed := make([]string, 0)
	for _, ref := range known {
		if _, desired := target[ref]; desired {
			continue
		}
		state := connection.states[ref]
		if state != nil && state.RemovalFailed {
			retryKey := "removal:" + ref.String()
			if state.RemovalRetryKey != retryKey {
				state.RemovalRetryKey = retryKey
				state.RemovalRetryUntil = now.Add(policy.Delay(state.FailureCount))
				state.RetryDelay = policy.Delay(state.FailureCount)
				continue
			}
			if now.Before(state.RemovalRetryUntil) {
				continue
			}
		}
		removed = append(removed, ref.Name)
		if state != nil {
			state.RemovalPending = true
			state.RemovalFailed = false
		}
	}
	sort.Strings(removed)
	return removed
}

func evaluateResource(
	connection *Connection,
	resource Resource,
	snapshot GraphSnapshot,
	now time.Time,
	policy BackoffPolicy,
	forced bool,
) resourceDecision {
	ref := resource.Ref()
	configFingerprint := ConfigFingerprint(resource)
	closureFingerprint := ClosureFingerprint(ref, snapshot)
	state := connection.states[ref]

	if forced {
		kind := ChangeAdded
		if state != nil && (state.AckedVersion != "" || state.SentVersion != "") {
			kind = ChangeUpdated
		}
		return resourceDecision{Include: true, Kind: kind}
	}

	if state != nil && state.AckedVersion == resource.Version && state.AckedConfigFP == configFingerprint {
		return resourceDecision{}
	}

	if state != nil &&
		state.FailedVersion == resource.Version &&
		state.FailedConfigFP == configFingerprint &&
		state.FailedClosureFP == closureFingerprint {
		return resourceDecision{}
	}

	if state != nil && state.FailureCount > 0 {
		retryKey := configFingerprint + "|" + closureFingerprint
		if state.RetryKey != retryKey {
			delay := policy.Delay(state.FailureCount)
			state.RetryKey = retryKey
			state.RetryDelay = delay
			state.RetryNotBefore = now.Add(delay)
			return resourceDecision{}
		}
		if now.Before(state.RetryNotBefore) {
			return resourceDecision{}
		}
	}

	kind := ChangeAdded
	if state != nil && (state.AckedVersion != "" || state.SentVersion != "") {
		kind = ChangeUpdated
	}
	return resourceDecision{Include: true, Kind: kind}
}

func hasForcedName(names map[string]struct{}, name string) bool {
	if names == nil {
		return false
	}
	_, ok := names[name]
	return ok
}
