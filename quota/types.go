package quota

import (
	"errors"

	"prescreen.local/ps-ce14ee4f3d/resource"
)

// Scope names supported by ResourceQuota.
const (
	ScopeTerminating    = "Terminating"
	ScopeNotTerminating = "NotTerminating"
	ScopeBestEffort     = "BestEffort"
	ScopeNotBestEffort  = "NotBestEffort"
	ScopePriorityClass  = "PriorityClass"
)

// ScopeSelector operators.
const (
	OpIn           = "In"
	OpNotIn        = "NotIn"
	OpExists       = "Exists"
	OpDoesNotExist = "DoesNotExist"
)

// ScopeSelectorRequirement mirrors v1.ScopedResourceSelectorRequirement.
type ScopeSelectorRequirement struct {
	ScopeName string
	Operator  string
	Values    []string
}

// ScopeSelector is the conjunction of all its requirements.
type ScopeSelector struct {
	MatchExpressions []ScopeSelectorRequirement
}

// ResourceQuota mirrors the resource-relevant subset of v1.ResourceQuota.
// Scopes is the legacy field; Selector is the scopeSelector field. A quota
// matches a pod only when every legacy scope and every selector expression
// matches.
type ResourceQuota struct {
	Name     string
	Hard     resource.ResourceList
	Scopes   []string
	Selector *ScopeSelector
}

// Decision reports the outcome of an atomic admission attempt.
type Decision struct {
	// Allowed is false when at least one matching quota would have been
	// exceeded; in that case no ledger entry changed.
	Allowed bool
	// Matched lists the names of the quotas that applied to the pod.
	Matched []string
	// Reason carries the first exceeded quota/resource detail on rejection.
	Reason string
}

// Sentinel errors exposed to callers.
var (
	// ErrExceeded means a matching quota's hard limit would be crossed.
	ErrExceeded = errors.New("quota: resource quota exceeded")
	// ErrAlreadyAdmitted means a pod with the same UID is already reserved.
	ErrAlreadyAdmitted = errors.New("quota: pod already admitted")
	// ErrUnknownPod means an update/release references an unknown UID.
	ErrUnknownPod = errors.New("quota: unknown pod")
	// ErrUnknownQuota means a referenced quota is not registered.
	ErrUnknownQuota = errors.New("quota: unknown resource quota")
	// ErrSelectorInvalid means a scope selector is malformed.
	ErrSelectorInvalid = errors.New("quota: invalid scope selector")
)
