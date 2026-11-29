package kraft

import (
	"fmt"
	"sort"
	"strings"
)

// VoterSet is an immutable set of controller node ids. The zero value is a
// valid empty set.
type VoterSet struct {
	voters []NodeID
}

// NewVoterSet constructs a sorted, duplicate-free voter set. Duplicate ids are
// collapsed; use NewVoterSetChecked when duplicates are an error.
func NewVoterSet(ids ...NodeID) VoterSet {
	if len(ids) == 0 {
		return VoterSet{}
	}
	seen := make(map[NodeID]struct{}, len(ids))
	voters := make([]NodeID, 0, len(ids))
	for _, id := range ids {
		if _, exists := seen[id]; exists {
			continue
		}
		seen[id] = struct{}{}
		voters = append(voters, id)
	}
	sort.Slice(voters, func(left, right int) bool {
		return voters[left] < voters[right]
	})
	return VoterSet{voters: voters}
}

// NewVoterSetChecked constructs a voter set and rejects duplicate ids.
func NewVoterSetChecked(ids []NodeID) (VoterSet, error) {
	if len(ids) == 0 {
		return VoterSet{}, nil
	}
	seen := make(map[NodeID]struct{}, len(ids))
	voters := make([]NodeID, 0, len(ids))
	for _, id := range ids {
		if _, exists := seen[id]; exists {
			return VoterSet{}, newError(CodeInvalidVoterSet, fmt.Sprintf("duplicate voter %s", id))
		}
		seen[id] = struct{}{}
		voters = append(voters, id)
	}
	sort.Slice(voters, func(left, right int) bool {
		return voters[left] < voters[right]
	})
	return VoterSet{voters: voters}, nil
}

// IDs returns a sorted copy of the voter ids.
func (set VoterSet) IDs() []NodeID {
	return append([]NodeID(nil), set.voters...)
}

// Len returns the number of voters.
func (set VoterSet) Len() int {
	return len(set.voters)
}

// Empty reports whether the set contains no voters.
func (set VoterSet) Empty() bool {
	return len(set.voters) == 0
}

// Contains reports whether id is a voter.
func (set VoterSet) Contains(id NodeID) bool {
	position := sort.Search(len(set.voters), func(index int) bool {
		return set.voters[index] >= id
	})
	return position < len(set.voters) && set.voters[position] == id
}

// Majority returns the number of votes needed for a majority. It returns zero
// for an empty set.
func (set VoterSet) Majority() int {
	if len(set.voters) == 0 {
		return 0
	}
	return len(set.voters)/2 + 1
}

// Equal reports whether two sets contain exactly the same voters.
func (set VoterSet) Equal(other VoterSet) bool {
	if len(set.voters) != len(other.voters) {
		return false
	}
	for index := range set.voters {
		if set.voters[index] != other.voters[index] {
			return false
		}
	}
	return true
}

// Clone returns an independent copy of the set.
func (set VoterSet) Clone() VoterSet {
	return VoterSet{voters: append([]NodeID(nil), set.voters...)}
}

// With returns a new set containing id.
func (set VoterSet) With(id NodeID) VoterSet {
	if set.Contains(id) {
		return set.Clone()
	}
	ids := append(set.IDs(), id)
	return NewVoterSet(ids...)
}

// Without returns a new set with id removed.
func (set VoterSet) Without(id NodeID) VoterSet {
	ids := make([]NodeID, 0, len(set.voters))
	for _, voterID := range set.voters {
		if voterID != id {
			ids = append(ids, voterID)
		}
	}
	return NewVoterSet(ids...)
}

// String returns a stable representation of the set.
func (set VoterSet) String() string {
	parts := make([]string, 0, len(set.voters))
	for _, id := range set.voters {
		parts = append(parts, id.String())
	}
	return "[" + strings.Join(parts, ",") + "]"
}

func validateVoterSet(set VoterSet) error {
	if set.Empty() {
		return newError(CodeInvalidVoterSet, "voter set must not be empty")
	}
	for index := 1; index < len(set.voters); index++ {
		if set.voters[index-1] >= set.voters[index] {
			return newError(CodeInvalidVoterSet, "voter set must be sorted and duplicate-free")
		}
	}
	return nil
}

func isSingleVoterChange(previous VoterSet, next VoterSet) bool {
	if previous.Equal(next) {
		return false
	}
	added := 0
	removed := 0
	for _, id := range next.IDs() {
		if !previous.Contains(id) {
			added++
		}
	}
	for _, id := range previous.IDs() {
		if !next.Contains(id) {
			removed++
		}
	}
	return added <= 1 && removed <= 1 && added+removed == 1
}
