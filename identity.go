package cilium

import (
	"errors"
	"fmt"
	"sort"
	"strconv"
	"strings"
	"sync"
)

// Identity is a 24-bit numeric security identity. Endpoints that carry the same
// canonical label set share an identity, which lets the data plane use a single
// number instead of expanding every pod IP into rules.
type Identity uint32

const (
	// IdentityAny is used by policy maps as the wildcard identity. It is never
	// handed out by an allocator.
	IdentityAny Identity = 0
	// IdentityHost and IdentityWorld are reserved Cilium-style identities.
	IdentityHost  Identity = 1
	IdentityWorld Identity = 2

	// MaxIdentity is the largest value representable by a 24-bit identity.
	MaxIdentity Identity = 0xFFFFFF

	// FirstAllocatableIdentity leaves the low values available for reserved
	// identities used by the data plane.
	FirstAllocatableIdentity Identity = 256
)

var (
	// ErrIdentityExhausted is returned after all 24-bit identities have been
	// consumed.
	ErrIdentityExhausted = errors.New("cilium: security identity space exhausted")
	// ErrUnknownIdentity is returned when releasing or inspecting an identity
	// that is not currently allocated.
	ErrUnknownIdentity = errors.New("cilium: unknown security identity")
)

// LabelSet is a canonical set of key/value labels. A bare label is represented
// by an empty value.
type LabelSet map[string]string

// NewLabelSet constructs a label set from strings of the form "key=value" or
// "key". Later duplicates win.
func NewLabelSet(labels ...string) LabelSet {
	out := make(LabelSet, len(labels))
	for _, label := range labels {
		key, value, found := strings.Cut(label, "=")
		key = strings.TrimSpace(key)
		if key == "" {
			continue
		}
		if !found {
			value = ""
		}
		out[key] = value
	}
	return out
}

// LabelsFromMap copies a map into a LabelSet.
func LabelsFromMap(labels map[string]string) LabelSet {
	out := make(LabelSet, len(labels))
	for key, value := range labels {
		out[key] = value
	}
	return out
}

// Clone returns a deep copy of the label set.
func (ls LabelSet) Clone() LabelSet {
	if ls == nil {
		return nil
	}
	out := make(LabelSet, len(ls))
	for key, value := range ls {
		out[key] = value
	}
	return out
}

// With returns a copy with one label set.
func (ls LabelSet) With(key, value string) LabelSet {
	out := ls.Clone()
	if out == nil {
		out = make(LabelSet, 1)
	}
	out[key] = value
	return out
}

// Equal reports whether two label sets contain exactly the same labels.
func (ls LabelSet) Equal(other LabelSet) bool {
	if len(ls) != len(other) {
		return false
	}
	for key, value := range ls {
		if other[key] != value {
			return false
		}
	}
	return true
}

// Key returns an unambiguous, order-independent key for the label set.
func (ls LabelSet) Key() string {
	if len(ls) == 0 {
		return ""
	}
	keys := make([]string, 0, len(ls))
	for key := range ls {
		keys = append(keys, key)
	}
	sort.Strings(keys)

	var b strings.Builder
	for _, key := range keys {
		value := ls[key]
		b.WriteString(strconv.Itoa(len(key)))
		b.WriteByte(':')
		b.WriteString(key)
		b.WriteByte('=')
		b.WriteString(strconv.Itoa(len(value)))
		b.WriteByte(':')
		b.WriteString(value)
		b.WriteByte(0)
	}
	return b.String()
}

// Sorted returns the labels in stable "key=value" form.
func (ls LabelSet) Sorted() []string {
	keys := make([]string, 0, len(ls))
	for key := range ls {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	out := make([]string, 0, len(keys))
	for _, key := range keys {
		if ls[key] == "" {
			out = append(out, key)
			continue
		}
		out = append(out, key+"="+ls[key])
	}
	return out
}

// MatchOperator is a label selector requirement operator.
type MatchOperator string

const (
	MatchIn           MatchOperator = "In"
	MatchNotIn        MatchOperator = "NotIn"
	MatchExists       MatchOperator = "Exists"
	MatchDoesNotExist MatchOperator = "DoesNotExist"
)

// LabelRequirement is one selector expression.
type LabelRequirement struct {
	Key      string
	Operator MatchOperator
	Values   []string
}

// LabelSelector selects label sets. An empty selector matches every label set.
type LabelSelector struct {
	MatchLabels      map[string]string
	MatchExpressions []LabelRequirement
}

// Selector builds a selector from an equality map.
func Selector(matchLabels map[string]string) LabelSelector {
	return LabelSelector{MatchLabels: LabelsFromMap(matchLabels)}
}

// Matches reports whether the selector matches labels.
func (selector LabelSelector) Matches(labels LabelSet) bool {
	for key, value := range selector.MatchLabels {
		actual, ok := labels[key]
		if !ok || actual != value {
			return false
		}
	}

	for _, requirement := range selector.MatchExpressions {
		actual, exists := labels[requirement.Key]
		switch requirement.Operator {
		case MatchIn:
			if !exists || !stringIn(actual, requirement.Values) {
				return false
			}
		case MatchNotIn:
			if exists && stringIn(actual, requirement.Values) {
				return false
			}
		case MatchExists:
			if !exists {
				return false
			}
		case MatchDoesNotExist:
			if exists {
				return false
			}
		default:
			return false
		}
	}
	return true
}

// Empty reports whether the selector matches all labels.
func (selector LabelSelector) Empty() bool {
	return len(selector.MatchLabels) == 0 && len(selector.MatchExpressions) == 0
}

// Validate checks selector operators.
func (selector LabelSelector) Validate() error {
	for key := range selector.MatchLabels {
		if key == "" {
			return errors.New("cilium: empty label key in selector")
		}
	}
	for _, requirement := range selector.MatchExpressions {
		if requirement.Key == "" {
			return errors.New("cilium: empty label key in selector expression")
		}
		switch requirement.Operator {
		case MatchIn, MatchNotIn:
			if len(requirement.Values) == 0 {
				return fmt.Errorf("cilium: selector operator %s requires values", requirement.Operator)
			}
		case MatchExists, MatchDoesNotExist:
		default:
			return fmt.Errorf("cilium: unsupported selector operator %q", requirement.Operator)
		}
	}
	return nil
}

func stringIn(value string, values []string) bool {
	for _, candidate := range values {
		if value == candidate {
			return true
		}
	}
	return false
}

type identityRecord struct {
	labels LabelSet
	refs   int
}

// IdentityAllocator maps canonical label sets to unique 24-bit identities. It
// is safe for concurrent use.
type IdentityAllocator struct {
	mu       sync.RWMutex
	byLabels map[string]Identity
	byID     map[Identity]*identityRecord
	next     Identity
	free     []Identity
}

// NewIdentityAllocator returns an allocator with the reserved low identities
// left untouched.
func NewIdentityAllocator() *IdentityAllocator {
	return &IdentityAllocator{
		byLabels: make(map[string]Identity),
		byID:     make(map[Identity]*identityRecord),
		next:     FirstAllocatableIdentity,
	}
}

// Allocate returns the identity for labels and takes one reference. The caller
// must call Release when the reference is no longer needed.
func (allocator *IdentityAllocator) Allocate(labels LabelSet) (Identity, error) {
	if allocator == nil {
		return IdentityAny, errors.New("cilium: nil identity allocator")
	}
	labels = labels.Clone()
	if labels == nil {
		labels = LabelSet{}
	}
	key := labels.Key()

	allocator.mu.Lock()
	defer allocator.mu.Unlock()

	if id, ok := allocator.byLabels[key]; ok {
		allocator.byID[id].refs++
		return id, nil
	}
	id, err := allocator.allocateLocked(labels, key)
	if err != nil {
		return IdentityAny, err
	}
	allocator.byID[id].refs = 1
	return id, nil
}

// GetOrAllocate is an alias for Allocate.
func (allocator *IdentityAllocator) GetOrAllocate(labels LabelSet) (Identity, error) {
	return allocator.Allocate(labels)
}

// Ensure returns the identity for labels without taking a reference. It is
// useful for identities derived from policy CIDRs that live for the lifetime of
// the compiler.
func (allocator *IdentityAllocator) Ensure(labels LabelSet) (Identity, error) {
	if allocator == nil {
		return IdentityAny, errors.New("cilium: nil identity allocator")
	}
	labels = labels.Clone()
	if labels == nil {
		labels = LabelSet{}
	}
	key := labels.Key()

	allocator.mu.Lock()
	defer allocator.mu.Unlock()

	if id, ok := allocator.byLabels[key]; ok {
		return id, nil
	}
	return allocator.allocateLocked(labels, key)
}

func (allocator *IdentityAllocator) allocateLocked(labels LabelSet, key string) (Identity, error) {
	var id Identity
	if len(allocator.free) > 0 {
		id = allocator.free[len(allocator.free)-1]
		allocator.free = allocator.free[:len(allocator.free)-1]
	} else {
		if allocator.next > MaxIdentity {
			return IdentityAny, ErrIdentityExhausted
		}
		id = allocator.next
		allocator.next++
	}
	allocator.byLabels[key] = id
	allocator.byID[id] = &identityRecord{labels: labels}
	return id, nil
}

// Acquire takes an additional reference on an existing identity.
func (allocator *IdentityAllocator) Acquire(id Identity) error {
	allocator.mu.Lock()
	defer allocator.mu.Unlock()
	record, ok := allocator.byID[id]
	if !ok {
		return ErrUnknownIdentity
	}
	record.refs++
	return nil
}

// Release drops one reference. When the last reference is released the
// identity is reclaimed and becomes available for reuse.
func (allocator *IdentityAllocator) Release(id Identity) error {
	if allocator == nil {
		return ErrUnknownIdentity
	}
	allocator.mu.Lock()
	defer allocator.mu.Unlock()

	record, ok := allocator.byID[id]
	if !ok {
		return ErrUnknownIdentity
	}
	if record.refs > 0 {
		record.refs--
	}
	if record.refs != 0 {
		return nil
	}

	delete(allocator.byID, id)
	delete(allocator.byLabels, record.labels.Key())
	allocator.free = append(allocator.free, id)
	return nil
}

// ReleaseLabels releases one reference for the identity associated with
// labels.
func (allocator *IdentityAllocator) ReleaseLabels(labels LabelSet) error {
	if allocator == nil {
		return ErrUnknownIdentity
	}
	key := labels.Key()
	allocator.mu.RLock()
	id, ok := allocator.byLabels[key]
	allocator.mu.RUnlock()
	if !ok {
		return ErrUnknownIdentity
	}
	return allocator.Release(id)
}

// Lookup returns the identity associated with labels without changing the
// reference count.
func (allocator *IdentityAllocator) Lookup(labels LabelSet) (Identity, bool) {
	if allocator == nil {
		return IdentityAny, false
	}
	allocator.mu.RLock()
	defer allocator.mu.RUnlock()
	id, ok := allocator.byLabels[labels.Key()]
	return id, ok
}

// Labels returns the label set attached to an identity.
func (allocator *IdentityAllocator) Labels(id Identity) (LabelSet, bool) {
	if allocator == nil {
		return nil, false
	}
	allocator.mu.RLock()
	defer allocator.mu.RUnlock()
	record, ok := allocator.byID[id]
	if !ok {
		return nil, false
	}
	return record.labels.Clone(), true
}

// RefCount returns the current reference count for an identity.
func (allocator *IdentityAllocator) RefCount(id Identity) int {
	if allocator == nil {
		return 0
	}
	allocator.mu.RLock()
	defer allocator.mu.RUnlock()
	record, ok := allocator.byID[id]
	if !ok {
		return 0
	}
	return record.refs
}

// Len returns the number of live identities, including unreferenced CIDR
// identities retained by the compiler.
func (allocator *IdentityAllocator) Len() int {
	if allocator == nil {
		return 0
	}
	allocator.mu.RLock()
	defer allocator.mu.RUnlock()
	return len(allocator.byID)
}

// IdentitySet returns the allocated identities in ascending order.
func (allocator *IdentityAllocator) IdentitySet() []Identity {
	if allocator == nil {
		return nil
	}
	allocator.mu.RLock()
	defer allocator.mu.RUnlock()
	out := make([]Identity, 0, len(allocator.byID))
	for id := range allocator.byID {
		out = append(out, id)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// ReclaimUnreferenced removes identities whose reference count is zero and for
// which predicate returns true. It is used by the policy compiler to release
// stale CIDR identities after a revision is built.
func (allocator *IdentityAllocator) ReclaimUnreferenced(predicate func(LabelSet) bool) int {
	if allocator == nil || predicate == nil {
		return 0
	}
	allocator.mu.Lock()
	defer allocator.mu.Unlock()

	reclaimed := 0
	for id, record := range allocator.byID {
		if record.refs != 0 || !predicate(record.labels) {
			continue
		}
		delete(allocator.byID, id)
		delete(allocator.byLabels, record.labels.Key())
		allocator.free = append(allocator.free, id)
		reclaimed++
	}
	return reclaimed
}
