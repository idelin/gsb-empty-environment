package tftpsec

import (
	"errors"
	"fmt"
	"strconv"
	"strings"
	"time"
)

// Wire protocol bounds mandated/suggested by the TFTP RFCs.
const (
	HardMinBlkSize = 8     // RFC 2348 minimum negotiated block size
	HardMaxBlkSize = 65464 // RFC 2348 maximum negotiated block size
	HardMaxWindow  = 65535 // RFC 7440 windowsize decimal ceiling
	HardMaxTimeout = 255   // RFC 2349 timeout range is 1..255 seconds
	DefaultBlkSize = 512   // RFC 1350 default block size
)

// WrapPolicy controls how the state machine handles the 16-bit block number
// transition 65535 -> 0.
type WrapPolicy int

const (
	// WrapDeny fails the transfer with ERROR code 4 when block 0 would be
	// used after block 65535. This is the secure default.
	WrapDeny WrapPolicy = iota
	// WrapAllow tracks an absolute (uint64) block sequence and safely maps the
	// wrapped wire block 0 to absolute sequence 65536.
	WrapAllow
)

// String implements fmt.Stringer.
func (w WrapPolicy) String() string {
	switch w {
	case WrapDeny:
		return "deny"
	case WrapAllow:
		return "allow"
	default:
		return fmt.Sprintf("WrapPolicy(%d)", int(w))
	}
}

// Policy is the server security policy applied to every request and session.
// The zero value is not usable; use DefaultPolicy and adjust fields.
type Policy struct {
	// MinBlkSize is the accepted lower bound for blksize (must be >= HardMinBlkSize).
	MinBlkSize int
	// MaxBlkSize is the policy upper bound for negotiated blksize (<= HardMaxBlkSize).
	MaxBlkSize int
	// MaxWindowSize caps the RFC 7440 windowsize option.
	MaxWindowSize int
	// MaxTimeoutSeconds caps the RFC 2349 timeout option.
	MaxTimeoutSeconds int
	// MaxWriteBytes is the hard quota for WRQ transfers (tsize and observed bytes).
	MaxWriteBytes int64
	// MaxAmplifyRatio bounds reply-bytes / request-bytes for the first
	// unauthenticated response to a request. Values <= 0 disable the check.
	MaxAmplifyRatio float64
	// MaxWindowBytes caps the total DATA payload bytes of one window burst.
	MaxWindowBytes int
	// MaxDatagramBytes rejects oversized inbound datagrams.
	MaxDatagramBytes int
	// Wrap selects the 65535 -> 0 block wrap behavior.
	Wrap WrapPolicy
	// MaxSessions caps concurrently tracked TID sessions.
	MaxSessions int
	// IdleTimeout after which finished/failed sessions are pruned.
	IdleTimeout time.Duration
	// MaxRetries is the number of timer-driven retransmissions before abort.
	MaxRetries int
}

// DefaultPolicy returns a hardened but interoperable policy: conservative
// block/window sizes, write quota 64 MiB, amplification ratio 64 and wrap deny.
func DefaultPolicy() Policy {
	return Policy{
		MinBlkSize:        HardMinBlkSize,
		MaxBlkSize:        1428,
		MaxWindowSize:     16,
		MaxTimeoutSeconds: 30,
		MaxWriteBytes:     64 << 20,
		MaxAmplifyRatio:   64,
		MaxWindowBytes:    64 << 10,
		MaxDatagramBytes:  65535,
		Wrap:              WrapDeny,
		MaxSessions:       1024,
		IdleTimeout:       90 * time.Second,
		MaxRetries:        3,
	}
}

// Validate checks the policy itself for sane bounds.
func (p Policy) Validate() error {
	if p.MinBlkSize < HardMinBlkSize || p.MinBlkSize > HardMaxBlkSize {
		return fmt.Errorf("tftpsec: policy MinBlkSize must be in [%d,%d]", HardMinBlkSize, HardMaxBlkSize)
	}
	if p.MaxBlkSize < p.MinBlkSize || p.MaxBlkSize > HardMaxBlkSize {
		return fmt.Errorf("tftpsec: policy MaxBlkSize must be in [%d,%d] and >= MinBlkSize", p.MinBlkSize, HardMaxBlkSize)
	}
	if p.MaxWindowSize < 1 || p.MaxWindowSize > HardMaxWindow {
		return fmt.Errorf("tftpsec: policy MaxWindowSize must be in [1,%d]", HardMaxWindow)
	}
	if p.MaxTimeoutSeconds < 1 || p.MaxTimeoutSeconds > HardMaxTimeout {
		return fmt.Errorf("tftpsec: policy MaxTimeoutSeconds must be in [1,%d]", HardMaxTimeout)
	}
	if p.MaxWriteBytes <= 0 {
		return errors.New("tftpsec: policy MaxWriteBytes must be positive")
	}
	if p.MaxAmplifyRatio < 0 {
		return errors.New("tftpsec: policy MaxAmplifyRatio must be >= 0")
	}
	if p.MaxWindowBytes < p.MaxBlkSize {
		return fmt.Errorf("tftpsec: policy MaxWindowBytes (%d) must be >= MaxBlkSize (%d)", p.MaxWindowBytes, p.MaxBlkSize)
	}
	if p.MaxDatagramBytes < 4 || p.MaxDatagramBytes > 65535 {
		return fmt.Errorf("tftpsec: policy MaxDatagramBytes must be in [4,65535]")
	}
	if p.Wrap != WrapDeny && p.Wrap != WrapAllow {
		return fmt.Errorf("tftpsec: policy Wrap has invalid value %d", int(p.Wrap))
	}
	if p.MaxSessions <= 0 {
		return errors.New("tftpsec: policy MaxSessions must be positive")
	}
	if p.IdleTimeout <= 0 {
		return errors.New("tftpsec: policy IdleTimeout must be positive")
	}
	if p.MaxRetries < 0 {
		return errors.New("tftpsec: policy MaxRetries must be >= 0")
	}
	return nil
}

// Negotiated is the validated option set for one transfer. Accepted contains
// the canonical options to echo in OACK (except tsize on RRQ, whose value is
// replaced with the real file size by the engine).
type Negotiated struct {
	BlockSize  int
	WindowSize int
	Timeout    time.Duration
	HasTimeout bool
	HasTSize   bool
	TSize      int64
	HasBlkSize bool
	HasWindow  bool
	Accepted   []Option
}

// parseDecimal strictly parses a non-empty ASCII decimal string. It rejects
// signs, whitespace, hex prefixes and other non-digit smuggling content.
func parseDecimal(s string) (uint64, error) {
	if s == "" {
		return 0, fmt.Errorf("empty numeric value")
	}
	for i := 0; i < len(s); i++ {
		if s[i] < '0' || s[i] > '9' {
			return 0, fmt.Errorf("not a decimal integer: %q", s)
		}
	}
	n, err := strconv.ParseUint(s, 10, 64)
	if err != nil {
		return 0, fmt.Errorf("integer %q out of range: %w", s, err)
	}
	return n, nil
}

// ValidateOptions strictly validates raw request options against policy. It
// rejects duplicate keys (including case variants used for smuggling),
// non-numeric and out-of-range values, overflowed tsize and WRQ size quota
// forgery. isWrite selects WRQ semantics (tsize is a declared upload size).
func ValidateOptions(opts []Option, p Policy, isWrite bool) (*Negotiated, error) {
	neg := &Negotiated{BlockSize: DefaultBlkSize, WindowSize: 1, Timeout: time.Duration(p.MaxTimeoutSeconds) * time.Second}
	seen := make(map[string]int, len(opts))
	values := make(map[string]string, 4)

	for i, opt := range opts {
		key := strings.ToLower(opt.Key)
		if prev, dup := seen[key]; dup {
			return nil, wireError(ErrCodeBadOption, "duplicate option key %q at positions %d and %d (option smuggling blocked)", opt.Key, prev, i)
		}
		seen[key] = i
		values[key] = opt.Value
	}

	if raw, ok := values["blksize"]; ok {
		n, err := parseDecimal(raw)
		if err != nil {
			return nil, wireError(ErrCodeBadOption, "invalid blksize value: %v", err)
		}
		if n < uint64(p.MinBlkSize) || n > HardMaxBlkSize {
			return nil, wireError(ErrCodeBadOption, "blksize %d outside allowed wire range [%d,%d]", n, HardMinBlkSize, HardMaxBlkSize)
		}
		if n > uint64(p.MaxBlkSize) {
			return nil, wireError(ErrCodeBadOption, "blksize %d exceeds policy maximum %d", n, p.MaxBlkSize)
		}
		neg.BlockSize = int(n)
		neg.HasBlkSize = true
	}

	if raw, ok := values["windowsize"]; ok {
		n, err := parseDecimal(raw)
		if err != nil {
			return nil, wireError(ErrCodeBadOption, "invalid windowsize value: %v", err)
		}
		if n < 1 || n > HardMaxWindow {
			return nil, wireError(ErrCodeBadOption, "windowsize %d outside allowed range [1,%d]", n, HardMaxWindow)
		}
		if n > uint64(p.MaxWindowSize) {
			return nil, wireError(ErrCodeBadOption, "windowsize %d exceeds policy maximum %d", n, p.MaxWindowSize)
		}
		neg.WindowSize = int(n)
		neg.HasWindow = true
	}

	if raw, ok := values["timeout"]; ok {
		n, err := parseDecimal(raw)
		if err != nil {
			return nil, wireError(ErrCodeBadOption, "invalid timeout value: %v", err)
		}
		if n < 1 || n > HardMaxTimeout {
			return nil, wireError(ErrCodeBadOption, "timeout %d outside RFC range [1,%d] seconds", n, HardMaxTimeout)
		}
		if n > uint64(p.MaxTimeoutSeconds) {
			return nil, wireError(ErrCodeBadOption, "timeout %d exceeds policy maximum %d seconds", n, p.MaxTimeoutSeconds)
		}
		neg.Timeout = time.Duration(n) * time.Second
		neg.HasTimeout = true
	}

	if raw, ok := values["tsize"]; ok {
		for i := 0; i < len(raw); i++ {
			if raw[i] < '0' || raw[i] > '9' {
				return nil, wireError(ErrCodeBadOption, "invalid tsize value: %q", raw)
			}
		}
		size, err := strconv.ParseInt(raw, 10, 64)
		if err != nil {
			return nil, wireError(ErrCodeBadOption, "tsize value %q overflows int64 or is invalid", raw)
		}
		neg.HasTSize = true
		neg.TSize = size
		if isWrite && size > p.MaxWriteBytes {
			return nil, wireError(ErrCodeDiskFull, "WRQ tsize %d exceeds write quota %d bytes (forged size rejected)", size, p.MaxWriteBytes)
		}
	}

	// Amplification/window-burst cap: at most MaxWindowBytes payload bytes may
	// be emitted in one window, even before per-packet ratio checks.
	burst := int64(neg.BlockSize) * int64(neg.WindowSize)
	if burst > int64(p.MaxWindowBytes) {
		return nil, wireError(ErrCodeBadOption, "option combination blksize=%d windowsize=%d yields %d-byte window burst exceeding policy %d", neg.BlockSize, neg.WindowSize, burst, p.MaxWindowBytes)
	}

	// Canonical OACK options in fixed order; unknown keys are not negotiated.
	if neg.HasBlkSize {
		neg.Accepted = append(neg.Accepted, Option{Key: "blksize", Value: strconv.Itoa(neg.BlockSize)})
	}
	if neg.HasTSize && isWrite {
		neg.Accepted = append(neg.Accepted, Option{Key: "tsize", Value: strconv.FormatInt(neg.TSize, 10)})
	}
	if neg.HasTimeout {
		neg.Accepted = append(neg.Accepted, Option{Key: "timeout", Value: strconv.Itoa(int(neg.Timeout / time.Second))})
	}
	if neg.HasWindow {
		neg.Accepted = append(neg.Accepted, Option{Key: "windowsize", Value: strconv.Itoa(neg.WindowSize)})
	}
	return neg, nil
}

// AmplificationViolation reports that a response turn exceeds the configured
// outbound/inbound byte ratio.
type AmplificationViolation struct {
	InBytes  int
	OutBytes int
	Ratio    float64
	MaxRatio float64
}

func (v *AmplificationViolation) Error() string {
	return fmt.Sprintf("tftpsec: amplification ratio %.1fx (%d reply bytes / %d request bytes) exceeds policy %.1fx", v.Ratio, v.OutBytes, v.InBytes, v.MaxRatio)
}

// AmplificationGuard enforces a maximum reply/request byte ratio for a single
// request/response turn. A ratio <= 0 disables the guard.
type AmplificationGuard struct {
	MaxRatio float64
}

// Check returns an *AmplificationViolation when outBytes is more than
// MaxRatio times inBytes (with a small floating-point tolerance).
func (g AmplificationGuard) Check(inBytes, outBytes int) error {
	if g.MaxRatio <= 0 {
		return nil
	}
	if inBytes <= 0 {
		return wireError(ErrCodeIllegalOperation, "cannot evaluate amplification for zero-length request")
	}
	ratio := float64(outBytes) / float64(inBytes)
	if ratio > g.MaxRatio+1e-9 {
		return &AmplificationViolation{InBytes: inBytes, OutBytes: outBytes, Ratio: ratio, MaxRatio: g.MaxRatio}
	}
	return nil
}
