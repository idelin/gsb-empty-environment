package stepup

import (
	"fmt"
	"time"
)

// defaultClockSkew tolerates small clock differences between the resource
// server and the authorization server when evaluating auth_time.
const defaultClockSkew = 30 * time.Second

// Policy describes the step-up requirements of one protected interface.
//
// ACRValues is the ordered set of acceptable authentication context class
// reference values, ordered from weakest assurance (index 0) to strongest.
// The order defines the rank used by the ACR floor check and is serialized
// verbatim, space separated, into the RFC 9470 acr_values challenge
// parameter.
//
// MinACR is the required ACR floor. It must name one of ACRValues. When it is
// empty the weakest entry, ACRValues[0], is the floor, so any listed level is
// accepted and an unlisted weaker ACR is rejected.
//
// MaxAge is the maximum permitted elapsed time since the active
// authentication event identified by auth_time. It must be positive.
//
// RequiredAMR optionally lists authentication method references of which at
// least one must appear in the credential's amr claim. A nil or empty slice
// disables the AMR constraint; amr is still parsed and carried in Claims.
//
// ClockSkew is the tolerated future-clock offset for auth_time. The zero
// value defaults to 30 seconds by Policy.normalized.
type Policy struct {
	ACRValues   []string
	MinACR      string
	MaxAge      time.Duration
	RequiredAMR []string
	ClockSkew   time.Duration
}

// NewPolicy validates the arguments and returns a ready-to-use Policy. With
// minACR empty the floor defaults to the first (weakest) ACR value.
func NewPolicy(acrValues []string, minACR string, maxAge time.Duration) (Policy, error) {
	p := Policy{
		ACRValues: append([]string(nil), acrValues...),
		MinACR:    minACR,
		MaxAge:    maxAge,
	}
	if err := p.Validate(); err != nil {
		return Policy{}, err
	}
	if p.MinACR == "" {
		p.MinACR = p.ACRValues[0]
	}
	return p, nil
}

// Validate reports whether the policy is usable.
func (p Policy) Validate() error {
	if len(p.ACRValues) == 0 {
		return fmt.Errorf("%w: ACRValues must contain at least one entry", ErrInvalidPolicy)
	}
	seen := make(map[string]struct{}, len(p.ACRValues))
	for i, acr := range p.ACRValues {
		if acr == "" {
			return fmt.Errorf("%w: ACRValues[%d] is empty", ErrInvalidPolicy, i)
		}
		if _, duplicate := seen[acr]; duplicate {
			return fmt.Errorf("%w: duplicate ACR value %q", ErrInvalidPolicy, acr)
		}
		seen[acr] = struct{}{}
	}
	if p.MinACR != "" {
		if _, ok := seen[p.MinACR]; !ok {
			return fmt.Errorf("%w: MinACR %q is not one of ACRValues", ErrInvalidPolicy, p.MinACR)
		}
	}
	if p.MaxAge <= 0 {
		return fmt.Errorf("%w: MaxAge must be a positive duration", ErrInvalidPolicy)
	}
	if p.ClockSkew < 0 {
		return fmt.Errorf("%w: ClockSkew must not be negative", ErrInvalidPolicy)
	}
	return nil
}

// normalized returns a copy with defaulted tolerance values.
func (p Policy) normalized() Policy {
	if p.ClockSkew == 0 {
		p.ClockSkew = defaultClockSkew
	}
	return p
}

// Rank returns the zero-based strength rank of acr in the ordered ladder.
// Rank 0 is the weakest level.
func (p Policy) Rank(acr string) (int, bool) {
	for i, value := range p.ACRValues {
		if value == acr {
			return i, true
		}
	}
	return 0, false
}

// FloorRank returns the rank of the required MinACR floor.
func (p Policy) FloorRank() int {
	if p.MinACR == "" {
		return 0
	}
	if rank, ok := p.Rank(p.MinACR); ok {
		return rank
	}
	return 0
}

// ACRSatisfied reports whether acr is a known ladder value at or above the
// configured floor.
func (p Policy) ACRSatisfied(acr string) bool {
	rank, ok := p.Rank(acr)
	return ok && rank >= p.FloorRank()
}

// AMRSatisfied reports whether the presented amr list intersects the
// required methods. A policy without RequiredAMR always accepts.
func (p Policy) AMRSatisfied(amr []string) bool {
	if len(p.RequiredAMR) == 0 {
		return true
	}
	for _, required := range p.RequiredAMR {
		for _, presented := range amr {
			if presented == required {
				return true
			}
		}
	}
	return false
}

// MaxAgeSeconds returns max_age as whole RFC 9470 seconds.
func (p Policy) MaxAgeSeconds() int64 {
	return int64(p.MaxAge / time.Second)
}
