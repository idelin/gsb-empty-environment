package rfc3161

import (
	"bytes"
	"encoding/asn1"
	"fmt"
	"time"
)

// parseGenTime enforces RFC 5280 4.1.2.5.2: GeneralizedTime in this profile
// is exactly "YYYYMMDDHHMMSSZ" - no fractional seconds, no UTC offsets.
func parseGenTime(raw asn1.RawValue) (time.Time, error) {
	if raw.Tag != asn1.TagGeneralizedTime || raw.Class != asn1.ClassUniversal || raw.IsCompound {
		return time.Time{}, fmt.Errorf("%w: genTime must be a primitive GeneralizedTime", ErrGenTime)
	}
	s := string(raw.Bytes)
	const layout = "20060102150405Z"
	if len(s) != len(layout) || s[len(s)-1] != 'Z' {
		return time.Time{}, fmt.Errorf("%w: genTime %q is not RFC 5280 UTC GeneralizedTime (YYYYMMDDHHMMSSZ)", ErrGenTime, s)
	}
	for i := 0; i < len(s)-1; i++ {
		if s[i] < '0' || s[i] > '9' {
			return time.Time{}, fmt.Errorf("%w: genTime %q contains non-numeric components", ErrGenTime, s)
		}
	}
	t, err := time.Parse(layout, s)
	if err != nil {
		return time.Time{}, fmt.Errorf("%w: illegal calendar value in genTime %q: %v", ErrGenTime, s, err)
	}
	return t, nil
}

// checkTSTInfoSemantics validates every TSTInfo field against the request
// binding and the local policy (version, policy, serial, imprint, nonce,
// accuracy). The genTime/validity window check lives in the main flow.
func checkTSTInfoSemantics(tst tstInfo, opts Options) error {
	if tst.Version != 1 {
		return fmt.Errorf("%w: version must be v1(1), got %d", ErrTSTInfo, tst.Version)
	}

	policyOK := false
	for _, p := range opts.AllowedPolicies {
		if p.Equal(tst.Policy) {
			policyOK = true
			break
		}
	}
	if !policyOK {
		return fmt.Errorf("%w: policy %v not allowlisted", ErrPolicy, tst.Policy)
	}

	if tst.SerialNumber <= 0 {
		return fmt.Errorf("%w: serialNumber %d must be a positive integer", ErrSerialNumber, tst.SerialNumber)
	}

	h, err := digestForOID(tst.MessageImprint.HashAlgorithm)
	if err != nil {
		return err
	}
	hasher := h.New()
	hasher.Write(opts.Data)
	if !bytes.Equal(hasher.Sum(nil), tst.MessageImprint.HashedMessage) {
		return fmt.Errorf("%w: hashedMessage does not match the digest of the supplied data", ErrMessageImprint)
	}

	// Nonce freshness binding: a request nonce makes the response nonce
	// mandatory and the INTEGER encodings must be byte-identical.
	if opts.ExpectedNonce != nil {
		if len(tst.Nonce.FullBytes) == 0 {
			return fmt.Errorf("%w: request carried a nonce but TSTInfo.nonce was stripped", ErrNonce)
		}
		want, err := asn1.Marshal(opts.ExpectedNonce)
		if err != nil {
			return fmt.Errorf("%w: cannot encode expected nonce: %v", ErrNonce, err)
		}
		if !bytes.Equal(want, tst.Nonce.FullBytes) {
			return fmt.Errorf("%w: TSTInfo.nonce does not equal the request nonce", ErrNonce)
		}
	}

	return checkAccuracy(tst.Accuracy, opts.MaxAccuracySeconds)
}

// checkAccuracy applies RFC 3161 2.4.2 component ranges (seconds:
// 0..999; millis/micros: 1..999) and the local policy ceiling expressed in
// whole seconds.
func checkAccuracy(a accuracy, maxSeconds int) error {
	totalMicros := int64(0)
	if a.Seconds.Present {
		if a.Seconds.Value < 0 || a.Seconds.Value > 999 {
			return fmt.Errorf("%w: accuracy.seconds %d out of range 0..999", ErrAccuracy, a.Seconds.Value)
		}
		totalMicros += int64(a.Seconds.Value) * 1_000_000
	}
	if a.Millis.Present {
		if a.Millis.Value < 1 || a.Millis.Value > 999 {
			return fmt.Errorf("%w: accuracy.millis %d out of range 1..999", ErrAccuracy, a.Millis.Value)
		}
		totalMicros += int64(a.Millis.Value) * 1000
	}
	if a.Micros.Present {
		if a.Micros.Value < 1 || a.Micros.Value > 999 {
			return fmt.Errorf("%w: accuracy.micros %d out of range 1..999", ErrAccuracy, a.Micros.Value)
		}
		totalMicros += int64(a.Micros.Value)
	}
	if maxSeconds > 0 && totalMicros > int64(maxSeconds)*1_000_000 {
		return fmt.Errorf("%w: accuracy %d microseconds exceeds policy ceiling of %d second(s)",
			ErrAccuracy, totalMicros, maxSeconds)
	}
	return nil
}
