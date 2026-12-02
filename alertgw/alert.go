package alertgw

import (
	"fmt"
	"hash/fnv"
	"sort"
	"time"
)

// LabelSet is the multidimensional label map attached to alerts and routes.
type LabelSet map[string]string

// Status is the lifecycle status of an alert.
type Status string

const (
	// StatusFiring means the alert condition is currently active.
	StatusFiring Status = "firing"
	// StatusResolved means the alert condition has recovered.
	StatusResolved Status = "resolved"
)

// Alert is one alert instance identified by Fingerprint. Labels carry the
// routing dimensions; Annotations carry human-readable context.
type Alert struct {
	// Fingerprint uniquely identifies the alert series. If empty it is
	// derived deterministically from Labels via FingerprintOf.
	Fingerprint string
	Labels      LabelSet
	Annotations LabelSet
	Status      Status
	StartsAt    time.Time
	// EndsAt is set when the alert resolves. A non-zero EndsAt implies
	// resolved status even if Status is left empty.
	EndsAt time.Time
}

// IsResolved reports whether the alert is in the recovered state.
func (a Alert) IsResolved() bool {
	return a.Status == StatusResolved || !a.EndsAt.IsZero()
}

// FingerprintOf returns a stable 64-bit hex fingerprint of a label set.
func FingerprintOf(labels LabelSet) string {
	keys := make([]string, 0, len(labels))
	for key := range labels {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	hasher := fnv.New64a()
	for _, key := range keys {
		fmt.Fprintf(hasher, "%s=%s\n", key, labels[key])
	}
	return fmt.Sprintf("%016x", hasher.Sum64())
}

// normalizeAlert returns a copy with a derived fingerprint and a consistent
// status field, stamping resolution time when a resolved alert omits it.
func normalizeAlert(a Alert, now time.Time) Alert {
	if a.Fingerprint == "" {
		a.Fingerprint = FingerprintOf(a.Labels)
	}
	if a.IsResolved() {
		a.Status = StatusResolved
		if a.EndsAt.IsZero() {
			a.EndsAt = now
		}
	} else {
		a.Status = StatusFiring
	}
	return a
}
