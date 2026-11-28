package crlmerge

import (
	"bytes"
	"fmt"
	"math/big"
	"time"
)

// Merge applies delta to base following RFC 5280 section 5.2.4. Both CRLs
// must already have been parsed and verified against their issuer and the
// evaluation time. Merge enforces the hard preconditions (identical issuer,
// AKI and IDP scope, number ordering) and returns an error if any of them is
// violated. Illegal removeFromCRL transitions are not hard errors: they are
// recorded in MergedCRL.Violations while the affected certificates stay
// revoked.
func Merge(base, delta *CRL) (*MergedCRL, error) {
	if base == nil || delta == nil {
		return nil, fmt.Errorf("%w: nil CRL argument", ErrMalformedCRL)
	}
	if base.IsDelta {
		return nil, ErrNotBaseCRL
	}
	if !delta.IsDelta {
		return nil, ErrNotDeltaCRL
	}

	// (a) Same issuer DN, authority key identifier and distribution point scope.
	if !bytes.Equal(base.Issuer.FullBytes, delta.Issuer.FullBytes) {
		return nil, fmt.Errorf("%w: issuer DN differs", ErrIDPMismatch)
	}
	if !akiEqual(base.AKI, delta.AKI) {
		return nil, fmt.Errorf("%w: authority key identifiers differ", ErrAKIMismatch)
	}
	if !idpEqual(base.IDP, delta.IDP) {
		return nil, ErrIDPMismatch
	}

	// (b) Base.cRLNumber >= Delta.baseCRLNumber and
	// Delta.cRLNumber > Base.cRLNumber.
	if base.CRLNumber.Cmp(delta.BaseCRLNumber) < 0 {
		return nil, fmt.Errorf("%w: base=%s delta.base=%s", ErrBaseNumberMismatch,
			base.CRLNumber.String(), delta.BaseCRLNumber.String())
	}
	if delta.CRLNumber.Cmp(base.CRLNumber) <= 0 {
		return nil, fmt.Errorf("%w: delta=%s base=%s", ErrNumberRollback,
			delta.CRLNumber.String(), base.CRLNumber.String())
	}

	merged := &MergedCRL{
		Base:    base,
		Delta:   delta,
		entries: make(map[string]*RevokedEntry),
	}

	for i := range base.Entries {
		e := base.Entries[i]
		merged.entries[entryKey(e.SerialNumber)] = &RevokedEntry{
			SerialNumber:   new(big.Int).Set(e.SerialNumber),
			RevocationDate: e.RevocationDate,
			Reason:         e.Reason,
		}
	}

	for i := range delta.Entries {
		change := delta.Entries[i]
		key := entryKey(change.SerialNumber)
		current, exists := merged.entries[key]

		if change.Reason == ReasonRemoveFromCRL {
			// Reason 8 may only release a certificate that the Base CRL
			// placed on certificateHold. Permanent revocations can never be
			// un-revoked by a Delta CRL.
			if !exists {
				merged.Violations = append(merged.Violations, UnrevocationViolation{
					SerialNumber:        new(big.Int).Set(change.SerialNumber),
					BaseReason:          ReasonUnspecified,
					DeltaRevocationDate: change.RevocationDate,
					Detail:              "removeFromCRL for serial absent from Base CRL",
				})
				continue
			}
			if current.Reason != ReasonCertificateHold {
				merged.Violations = append(merged.Violations, UnrevocationViolation{
					SerialNumber:        new(big.Int).Set(change.SerialNumber),
					BaseReason:          current.Reason,
					DeltaRevocationDate: change.RevocationDate,
					Detail:              "removeFromCRL attempted against permanently revoked certificate",
				})
				continue
			}
			delete(merged.entries, key)
			continue
		}

		merged.entries[key] = &RevokedEntry{
			SerialNumber:   new(big.Int).Set(change.SerialNumber),
			RevocationDate: change.RevocationDate,
			Reason:         change.Reason,
		}
	}

	return merged, nil
}

// VerifyAndMerge is a convenience wrapper that parses and verifies both CRLs
// against issuer at now, then merges them.
func VerifyAndMerge(baseDER, deltaDER []byte, issuer *IssuerCertificate, now time.Time) (*MergedCRL, error) {
	base, err := ParseCRL(baseDER)
	if err != nil {
		return nil, err
	}
	if err := base.Verify(issuer, now); err != nil {
		return nil, err
	}
	delta, err := ParseCRL(deltaDER)
	if err != nil {
		return nil, err
	}
	if err := delta.Verify(issuer, now); err != nil {
		return nil, err
	}
	return Merge(base, delta)
}

// Lookup returns the merged entry for serial, or nil when the certificate is
// good or was legitimately released from certificateHold.
func (m *MergedCRL) Lookup(serial *big.Int) *RevokedEntry {
	if m == nil {
		return nil
	}
	if e, ok := m.entries[entryKey(serial)]; ok {
		return e
	}
	return nil
}

// Revoked returns a stable snapshot of all entries in the merged CRL.
func (m *MergedCRL) Revoked() []RevokedEntry {
	out := make([]RevokedEntry, 0, len(m.entries))
	for _, e := range m.entries {
		out = append(out, *e)
	}
	return out
}

func entryKey(serial *big.Int) string {
	return serial.String()
}

func akiEqual(a, b *AKI) bool {
	if a == nil || b == nil {
		return a == b
	}
	if len(a.KeyIdentifier) != 0 || len(b.KeyIdentifier) != 0 {
		return bytes.Equal(a.KeyIdentifier, b.KeyIdentifier)
	}
	return bytes.Equal(a.rawValue, b.rawValue)
}

func idpEqual(a, b *IDP) bool {
	if a == nil || b == nil {
		return a == b
	}
	return bytes.Equal(a.rawValue, b.rawValue)
}
