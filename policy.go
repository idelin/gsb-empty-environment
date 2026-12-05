package stirshaken

import (
	"fmt"
	"strings"
)

// AttestationPolicy is the operator-configured number-segment policy table.
// Prefixes list carrier number segments (normalized E.164 digit prefixes)
// for which every accepted call MUST carry Full Attestation ("A"). Calls on
// such segments carrying "B"/"C", a compact token without attest, or no
// Identity header at all are adjudicated as attestation downgrades and
// rejected.
type AttestationPolicy struct {
	// mandatoryA is the normalized list of digit-prefix segments.
	mandatoryA []string
}

// NewAttestationPolicy builds a policy table from raw segment prefixes
// (visual separators and a leading '+' are tolerated).
func NewAttestationPolicy(mandatoryAPrefixes ...string) (*AttestationPolicy, error) {
	p := &AttestationPolicy{mandatoryA: make([]string, 0, len(mandatoryAPrefixes))}
	for _, raw := range mandatoryAPrefixes {
		n, err := NormalizeNumber(raw)
		if err != nil {
			return nil, fmt.Errorf("stirshaken: invalid mandatory-A segment %q: %w", raw, err)
		}
		p.mandatoryA = append(p.mandatoryA, n)
	}
	return p, nil
}

// AddMandatoryAPrefix appends a segment to the table.
func (p *AttestationPolicy) AddMandatoryAPrefix(rawPrefix string) error {
	if p == nil {
		return fmt.Errorf("stirshaken: nil policy")
	}
	n, err := NormalizeNumber(rawPrefix)
	if err != nil {
		return fmt.Errorf("stirshaken: invalid mandatory-A segment %q: %w", rawPrefix, err)
	}
	p.mandatoryA = append(p.mandatoryA, n)
	return nil
}

// MandatoryAPrefixes returns a copy of the registered prefixes.
func (p *AttestationPolicy) MandatoryAPrefixes() []string {
	if p == nil {
		return nil
	}
	out := make([]string, len(p.mandatoryA))
	copy(out, p.mandatoryA)
	return out
}

// RequiresFullAttestation reports whether normalizedTN belongs to a registered
// mandatory-"A" segment.
func (p *AttestationPolicy) RequiresFullAttestation(normalizedTN string) bool {
	if p == nil {
		return false
	}
	for _, prefix := range p.mandatoryA {
		if normalizedTN == prefix || strings.HasPrefix(normalizedTN, prefix) {
			return true
		}
	}
	return false
}

// Check enforces the downgrade policy for a call whose normalized originating
// number is normalizedTN and whose decoded attestation level is attest ("" for
// a compact token or a call without Identity).
func (p *AttestationPolicy) Check(normalizedTN, attest string) error {
	if p == nil || !p.RequiresFullAttestation(normalizedTN) {
		return nil
	}
	if attest == AttestFull {
		return nil
	}
	level := attest
	if level == "" {
		level = "<none>"
	}
	return fmt.Errorf("%w: segment containing %s requires attest=A but received %q",
		ErrAttestDowngrade, normalizedTN, level)
}
