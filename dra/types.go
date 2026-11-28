// Package dra implements deterministic, dependency-free dynamic resource
// allocation (DRA) with backtracking for Kubernetes-style structured
// parameters.
//
// The package models a small but complete subset of the DRA API:
//
//   - ResourceSlices contain devices with typed attributes, per-device
//     capacity values, and consumption of slice-level shared counters.
//   - ResourceClaims contain ordered requests. A request is either an
//     ExactCount request, an All request, or an ordered FirstAvailable list of
//     subrequests.
//   - Claim-level MatchAttribute and DistinctAttribute constraints relate
//     devices selected by multiple requests.
//   - Non-admin devices are exclusive within a node. AdminAccess requests may
//     observe devices that are already in use and do not reserve devices or
//     shared counters.
//
// Solve explores candidate allocations with constraint and capacity pruning.
// It returns a complete allocation on one node. FirstAvailable alternatives are
// a hard preference order; among solutions with the same alternative choices,
// the result with the fewest fragmented shared-counter pools wins, with
// lexicographic device references as the final tie-breaker. All ordering is
// deterministic.
package dra

import (
	"errors"
	"fmt"
)

// Sentinel errors returned by the package. Callers can use errors.Is.
var (
	// ErrInvalidInput indicates malformed inventory or claim data.
	ErrInvalidInput = errors.New("dra: invalid input")
	// ErrUnsatisfiable indicates that no complete allocation exists.
	ErrUnsatisfiable = errors.New("dra: unsatisfiable")
	// ErrExpression indicates an expression parsing or evaluation problem.
	ErrExpression = errors.New("dra: expression error")
)

// Kind is the type of a device attribute.
type Kind string

const (
	KindString Kind = "string"
	KindInt    Kind = "int"
	KindBool   Kind = "bool"
	KindSemver Kind = "semver"
)

// Attribute is a typed scalar device attribute.
//
// Construct attributes with StringAttr, IntAttr, BoolAttr, or SemverAttr.
// String holds string and semver text; Int and Bool hold their respective
// values.
type Attribute struct {
	Kind   Kind   `json:"kind"`
	String string `json:"string,omitempty"`
	Int    int64  `json:"int,omitempty"`
	Bool   bool   `json:"bool,omitempty"`
}

// StringAttr returns a string attribute.
func StringAttr(v string) Attribute { return Attribute{Kind: KindString, String: v} }

// IntAttr returns an integer attribute.
func IntAttr(v int64) Attribute { return Attribute{Kind: KindInt, Int: v} }

// BoolAttr returns a boolean attribute.
func BoolAttr(v bool) Attribute { return Attribute{Kind: KindBool, Bool: v} }

// SemverAttr returns a semantic-version attribute. The version is parsed and
// validated when the inventory is built.
func SemverAttr(v string) Attribute { return Attribute{Kind: KindSemver, String: v} }

// AllocationMode is the allocation mode of a request or subrequest.
type AllocationMode string

const (
	// ExactCount allocates exactly Count matching devices.
	ExactCount AllocationMode = "ExactCount"
	// All allocates every matching device that is currently available. An All
	// request with no available matching devices is unsatisfiable.
	All AllocationMode = "All"

	// Longer aliases are provided for readability at call sites.
	AllocationModeExactCount = ExactCount
	AllocationModeAll        = All
)

// SubRequest is one alternative in a FirstAvailable request list.
type SubRequest struct {
	Name           string         `json:"name"`
	AllocationMode AllocationMode `json:"allocationMode,omitempty"`
	Count          int            `json:"count,omitempty"`
	Selectors      []string       `json:"selectors,omitempty"`
}

// Request is one request in a ResourceClaim.
//
// A request either has FirstAvailable populated (in which case Count,
// AllocationMode, and Selectors must be empty) or is a single ExactCount/All
// request. Leaving AllocationMode empty means ExactCount.
// AdminAccess may be set on either form and applies to the chosen
// alternative.
type Request struct {
	Name           string         `json:"name"`
	AdminAccess    bool           `json:"adminAccess,omitempty"`
	AllocationMode AllocationMode `json:"allocationMode,omitempty"`
	Count          int            `json:"count,omitempty"`
	Selectors      []string       `json:"selectors,omitempty"`
	FirstAvailable []SubRequest   `json:"firstAvailable,omitempty"`
}

// Constraint relates devices selected by two or more requests.
//
// Requests lists the request names to which the constraint applies. An empty
// list means every request in the claim. Exactly one of MatchAttribute and
// DistinctAttribute must be set.
//
// MatchAttribute requires every selected device in the listed requests to have
// the same value for the named attribute. DistinctAttribute requires every
// selected device in the listed requests to have a different value. Both
// constraints include devices selected by multiple devices of a single
// request.
type Constraint struct {
	Requests          []string `json:"requests,omitempty"`
	MatchAttribute    string   `json:"matchAttribute,omitempty"`
	DistinctAttribute string   `json:"distinctAttribute,omitempty"`
}

// ResourceClaim is a request for devices on one node.
type ResourceClaim struct {
	Name        string       `json:"name"`
	Requests    []Request    `json:"requests"`
	Constraints []Constraint `json:"constraints,omitempty"`
}

// Device is one allocatable device in a ResourceSlice.
//
// Capacity holds device-level integer values. They are visible to expressions
// as "capacity.<name>" and, when no attribute with the same name exists, as a
// bare identifier. ConsumesCounters maps a shared counter name in the
// containing slice to the number of units this device consumes when allocated
// non-administratively.
type Device struct {
	Name             string               `json:"name"`
	Attributes       map[string]Attribute `json:"attributes,omitempty"`
	Capacity         map[string]int64     `json:"capacity,omitempty"`
	ConsumesCounters map[string]int64     `json:"consumesCounters,omitempty"`
}

// ResourceSlice is a set of devices and shared-counter pools published by one
// driver on one node.
//
// Name identifies the slice in counter-usage output. When empty, a stable name
// is derived from Pool. SharedCounters maps counter names to total capacities
// for this slice.
type ResourceSlice struct {
	Name           string           `json:"name,omitempty"`
	Pool           string           `json:"pool"`
	Node           string           `json:"node,omitempty"`
	Driver         string           `json:"driver,omitempty"`
	Devices        []Device         `json:"devices,omitempty"`
	SharedCounters map[string]int64 `json:"sharedCounters,omitempty"`
}

// Node is a node and its published ResourceSlices.
type Node struct {
	Name   string          `json:"name"`
	Slices []ResourceSlice `json:"slices,omitempty"`
}

// DeviceRef identifies a device. Pool and Device uniquely identify a device
// within a node; Slice is informational. Node is optional in ExistingAllocation
// references but always populated in results.
type DeviceRef struct {
	Node   string `json:"node,omitempty"`
	Pool   string `json:"pool"`
	Slice  string `json:"slice,omitempty"`
	Device string `json:"device"`
}

// CounterRef identifies one shared-counter pool within a node.
type CounterRef struct {
	Node    string `json:"node"`
	Pool    string `json:"pool"`
	Slice   string `json:"slice,omitempty"`
	Counter string `json:"counter"`
}

// CounterConsumption is the number of counter units charged by one allocated
// device. AdminAccess devices are not charged and therefore have no entries.
type CounterConsumption struct {
	Pool    string `json:"pool"`
	Slice   string `json:"slice,omitempty"`
	Counter string `json:"counter"`
	Amount  int64  `json:"amount"`
}

// CounterUsage describes a shared counter before and after this allocation.
type CounterUsage struct {
	CounterRef
	// Capacity is the total size of the counter pool.
	Capacity int64 `json:"capacity"`
	// ExistingConsumed is the total already consumed by non-admin existing
	// allocations before this claim.
	ExistingConsumed int64 `json:"existingConsumed"`
	// ConsumedByClaim is the amount charged by this claim's non-admin
	// allocations. AdminAccess allocations are never charged.
	ConsumedByClaim int64 `json:"consumedByClaim"`
	// Remaining is the balance after existing allocations and this claim.
	Remaining int64 `json:"remaining"`
}

// ExistingAllocation records devices that are already in use by another claim
// (or by an earlier allocation of this claim).
//
// Unless AdminAccess is true, the devices are unavailable to non-admin
// requests and their declared shared-counter consumption is removed from the
// initial counter balances.
//
// Node is used as the node for device references that leave DeviceRef.Node
// empty. A DeviceRef.Node, when set, takes precedence.
type ExistingAllocation struct {
	Claim       string      `json:"claim,omitempty"`
	Node        string      `json:"node,omitempty"`
	Devices     []DeviceRef `json:"devices"`
	AdminAccess bool        `json:"adminAccess,omitempty"`
}

// AllocatedDevice is one device selected for a request.
type AllocatedDevice struct {
	DeviceRef
	Counters []CounterConsumption `json:"counters,omitempty"`
}

// RequestAllocation is the allocation of one claim request.
type RequestAllocation struct {
	Request        string            `json:"request"`
	SubRequest     string            `json:"subRequest,omitempty"`
	AdminAccess    bool              `json:"adminAccess,omitempty"`
	Devices        []AllocatedDevice `json:"devices"`
	SharedCounters []CounterUsage    `json:"sharedCounters,omitempty"`
}

// AllocationResult is a complete, deterministic allocation for one claim on
// one node.
type AllocationResult struct {
	Claim          string              `json:"claim"`
	Node           string              `json:"node"`
	Requests       []RequestAllocation `json:"requests"`
	SharedCounters []CounterUsage      `json:"sharedCounters,omitempty"`
	// Fragmentation is the number of shared-counter pools on the selected node
	// that are left with 0 < remaining < capacity after the allocation.
	Fragmentation int `json:"fragmentation"`
	// FragmentedCounters lists the pools counted by Fragmentation.
	FragmentedCounters []CounterRef `json:"fragmentedCounters,omitempty"`
}

// String implements fmt.Stringer for Kind.
func (k Kind) String() string { return string(k) }

// Normalized returns ExactCount for the empty allocation mode.
func (m AllocationMode) Normalized() AllocationMode {
	if m == "" {
		return ExactCount
	}
	return m
}

func invalid(format string, args ...any) error {
	return fmt.Errorf("%w: %s", ErrInvalidInput, fmt.Sprintf(format, args...))
}
