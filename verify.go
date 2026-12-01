package ct

import (
	"crypto"
	"crypto/ecdsa"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/x509"
	"fmt"
	"math"
	"sort"
	"time"
)

// LogIDFromPublicKey computes the RFC 6962 log ID: SHA-256 over the DER
// encoding of the log's SubjectPublicKeyInfo.
func LogIDFromPublicKey(pub crypto.PublicKey) (LogID, error) {
	der, err := x509.MarshalPKIXPublicKey(pub)
	if err != nil {
		return LogID{}, fmt.Errorf("ct: marshal log public key: %w", err)
	}
	sum := sha256.Sum256(der)
	var id LogID
	copy(id[:], sum[:])
	return id, nil
}

// VerifySCTSignature verifies the SCT's DigitallySigned value over signedData
// using the supplied log public key.
func VerifySCTSignature(sct SCT, signedData []byte, pub crypto.PublicKey) error {
	if sct.Version != VersionV1 {
		return fmt.Errorf("%w: %d", ErrUnsupportedVersion, sct.Version)
	}
	if sct.HashAlgorithm != HashSHA256 {
		return fmt.Errorf("ct: unsupported SCT hash algorithm %d", sct.HashAlgorithm)
	}
	if len(sct.Signature) == 0 {
		return fmt.Errorf("ct: empty SCT signature")
	}
	digest := sha256.Sum256(signedData)

	switch sct.SignatureAlgorithm {
	case SignatureRSA:
		key, ok := pub.(*rsa.PublicKey)
		if !ok {
			return fmt.Errorf("ct: RSA SCT is not paired with an RSA public key")
		}
		if err := rsa.VerifyPKCS1v15(key, crypto.SHA256, digest[:], sct.Signature); err != nil {
			return fmt.Errorf("ct: invalid RSA SCT signature: %w", err)
		}
	case SignatureECDSA:
		key, ok := pub.(*ecdsa.PublicKey)
		if !ok {
			return fmt.Errorf("ct: ECDSA SCT is not paired with an ECDSA public key")
		}
		if !ecdsa.VerifyASN1(key, digest[:], sct.Signature) {
			return fmt.Errorf("ct: invalid ECDSA SCT signature")
		}
	default:
		return fmt.Errorf("ct: unsupported SCT signature algorithm %d", sct.SignatureAlgorithm)
	}
	return nil
}

// Verify verifies sct against entry using the supplied log public key.
func (s SCT) Verify(entry Entry, pub crypto.PublicKey) error {
	signedData, err := entry.SignedData(s.Timestamp, s.Extensions)
	if err != nil {
		return err
	}
	return VerifySCTSignature(s, signedData, pub)
}

// TrustedLog is a log accepted by local policy.
type TrustedLog struct {
	LogID     LogID
	Operator  string
	PublicKey crypto.PublicKey
}

// Policy controls SCT verification and multi-operator acceptance.
type Policy struct {
	// Logs is the local trusted-log set. Duplicate log IDs are rejected as
	// ambiguous configuration.
	Logs []TrustedLog

	// MinDistinctOperators is the minimum number of distinct operators that
	// must have produced valid SCTs. Values below the RFC 6962-style minimum
	// of two are raised to two.
	MinDistinctOperators int

	// MaxFutureSkew is how far an SCT timestamp may exceed Now. A negative
	// value is treated as zero.
	MaxFutureSkew time.Duration

	// Now is the verifier clock. Zero means time.Now().
	Now time.Time
}

// VerifiedSCT records a cryptographically valid SCT that matched local policy.
type VerifiedSCT struct {
	SCT      SCT
	Operator string
	LogID    LogID
}

// RejectedSCT records an SCT that was not accepted.
type RejectedSCT struct {
	SCT    SCT
	Reason error
}

// VerifyResult reports which SCTs were accepted and how many distinct
// operators they represent.
type VerifyResult struct {
	Verified          []VerifiedSCT
	Rejected          []RejectedSCT
	DistinctOperators []string
}

// VerifySCTList verifies the SCTs against entry and policy.
//
// Only SCTs from trusted logs with valid signatures and acceptable timestamps
// count toward the distinct-operator requirement. Logs absent from policy
// never count. The function returns an error when fewer than the required
// number of distinct operators are represented.
func VerifySCTList(scts []SCT, entry Entry, policy Policy) (VerifyResult, error) {
	var result VerifyResult

	logs := make(map[LogID]TrustedLog, len(policy.Logs))
	for i, log := range policy.Logs {
		if log.PublicKey == nil {
			return result, fmt.Errorf("ct: trusted log %d has no public key", i)
		}
		if _, exists := logs[log.LogID]; exists {
			return result, fmt.Errorf("ct: duplicate trusted log ID %s", log.LogID)
		}
		logs[log.LogID] = log
	}

	now := policy.Now
	if now.IsZero() {
		now = time.Now()
	}
	skew := policy.MaxFutureSkew
	if skew < 0 {
		skew = 0
	}
	minOperators := policy.MinDistinctOperators
	if minOperators < DefaultMinDistinctOperators {
		minOperators = DefaultMinDistinctOperators
	}

	operatorSet := make(map[string]struct{})
	for _, sct := range scts {
		log, ok := logs[sct.LogID]
		if !ok {
			result.Rejected = append(result.Rejected, RejectedSCT{
				SCT:    sct,
				Reason: fmt.Errorf("ct: log %s is not trusted", sct.LogID),
			})
			continue
		}
		if err := checkSCTTimestamp(sct.Timestamp, now, skew); err != nil {
			result.Rejected = append(result.Rejected, RejectedSCT{SCT: sct, Reason: err})
			continue
		}
		if err := sct.Verify(entry, log.PublicKey); err != nil {
			result.Rejected = append(result.Rejected, RejectedSCT{SCT: sct, Reason: err})
			continue
		}

		result.Verified = append(result.Verified, VerifiedSCT{
			SCT:      sct,
			Operator: log.Operator,
			LogID:    log.LogID,
		})
		operatorSet[log.Operator] = struct{}{}
	}

	for operator := range operatorSet {
		result.DistinctOperators = append(result.DistinctOperators, operator)
	}
	sort.Strings(result.DistinctOperators)

	if len(operatorSet) < minOperators {
		return result, fmt.Errorf(
			"ct: policy requires %d distinct log operators, got %d (%d SCTs rejected)",
			minOperators, len(operatorSet), len(result.Rejected))
	}
	return result, nil
}

func checkSCTTimestamp(timestamp uint64, now time.Time, skew time.Duration) error {
	if timestamp > math.MaxInt64 {
		return fmt.Errorf("ct: SCT timestamp overflows time range")
	}
	limit := now.Add(skew)
	if time.UnixMilli(int64(timestamp)).After(limit) {
		return fmt.Errorf("ct: SCT timestamp %d ms is later than allowed clock limit", timestamp)
	}
	return nil
}
