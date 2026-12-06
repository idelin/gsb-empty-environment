package tftpsec

import (
	"errors"
	"testing"
)

func TestDefaultPolicyValid(t *testing.T) {
	if err := DefaultPolicy().Validate(); err != nil {
		t.Fatalf("DefaultPolicy invalid: %v", err)
	}
	bad := DefaultPolicy()
	bad.MaxBlkSize = 100000
	if err := bad.Validate(); err == nil {
		t.Error("MaxBlkSize above hard cap must fail validation")
	}
	bad = DefaultPolicy()
	bad.MaxWindowSize = 0
	if err := bad.Validate(); err == nil {
		t.Error("MaxWindowSize=0 must fail validation")
	}
}

func TestValidateOptionsLegalNegotiation(t *testing.T) {
	pol := testPolicy()
	neg, err := ValidateOptions([]Option{
		{Key: "blksize", Value: "1024"},
		{Key: "tsize", Value: "4096"},
		{Key: "timeout", Value: "10"},
		{Key: "windowsize", Value: "4"},
	}, pol, true)
	if err != nil {
		t.Fatalf("ValidateOptions: %v", err)
	}
	if neg.BlockSize != 1024 || neg.WindowSize != 4 {
		t.Errorf("neg = blk %d win %d", neg.BlockSize, neg.WindowSize)
	}
	if neg.Timeout.Seconds() != 10 {
		t.Errorf("timeout = %v", neg.Timeout)
	}
	if !neg.HasTSize || neg.TSize != 4096 {
		t.Errorf("tsize = %+v", neg)
	}
	am := optionMap(&Packet{Options: neg.Accepted})
	if am["blksize"] != "1024" || am["windowsize"] != "4" || am["timeout"] != "10" || am["tsize"] != "4096" {
		t.Errorf("OACK options = %v", am)
	}

	// No options -> RFC defaults.
	neg0, err := ValidateOptions(nil, pol, false)
	if err != nil {
		t.Fatal(err)
	}
	if neg0.BlockSize != DefaultBlkSize || neg0.WindowSize != 1 || len(neg0.Accepted) != 0 {
		t.Errorf("defaults wrong: %+v", neg0)
	}
}

func TestValidateOptionsDuplicateSmuggling(t *testing.T) {
	pol := testPolicy()
	cases := [][]Option{
		{{Key: "blksize", Value: "1024"}, {Key: "blksize", Value: "2048"}},
		{{Key: "BlkSize", Value: "1024"}, {Key: "BLKSIZE", Value: "2048"}},
		{{Key: "tsize", Value: "1"}, {Key: "TSize", Value: "2"}},
		{{Key: "windowsize", Value: "2"}, {Key: "Windowsize", Value: "8"}},
	}
	for i, opts := range cases {
		_, err := ValidateOptions(opts, pol, false)
		if err == nil {
			t.Errorf("case %d: duplicate options accepted: %+v", i, opts)
			continue
		}
		we := AsWireError(err)
		if we == nil || we.Code != ErrCodeBadOption {
			t.Errorf("case %d: want WireError code %d, got %v", i, ErrCodeBadOption, err)
		}
	}
}

func TestValidateOptionsNumericAndRangeBounds(t *testing.T) {
	base := func() Policy {
		p := DefaultPolicy()
		p.MaxBlkSize = 4096
		p.MaxWindowSize = 16
		p.MaxTimeoutSeconds = 30
		p.MaxWriteBytes = 1024
		p.MaxWindowBytes = 65536
		return p
	}

	type tc struct {
		key   string
		value string
		write bool
		code  uint16
	}
	bad := []tc{
		{"blksize", "0", false, ErrCodeBadOption},
		{"blksize", "7", false, ErrCodeBadOption},
		{"blksize", "65465", false, ErrCodeBadOption},
		{"blksize", "-1", false, ErrCodeBadOption},
		{"blksize", "+1024", false, ErrCodeBadOption},
		{"blksize", " 1024", false, ErrCodeBadOption},
		{"blksize", "0x400", false, ErrCodeBadOption},
		{"blksize", "abc", false, ErrCodeBadOption},
		{"blksize", "99999999999999999999999", false, ErrCodeBadOption},
		{"blksize", "8192", false, ErrCodeBadOption}, // exceeds policy MaxBlkSize 4096
		{"windowsize", "0", false, ErrCodeBadOption},
		{"windowsize", "65536", false, ErrCodeBadOption},
		{"windowsize", "17", false, ErrCodeBadOption}, // exceeds policy 16
		{"windowsize", "x", false, ErrCodeBadOption},
		{"timeout", "0", false, ErrCodeBadOption},
		{"timeout", "256", false, ErrCodeBadOption},
		{"timeout", "31", false, ErrCodeBadOption}, // exceeds policy 30
		{"timeout", "1.5", false, ErrCodeBadOption},
		{"tsize", "99999999999999999999999", true, ErrCodeBadOption}, // overflow
		{"tsize", "2048", true, ErrCodeDiskFull},                     // WRQ quota forgery
	}
	for i, c := range bad {
		pol := base()
		_, err := ValidateOptions([]Option{{Key: c.key, Value: c.value}}, pol, c.write)
		if err == nil {
			t.Errorf("bad[%d] %s=%s accepted", i, c.key, c.value)
			continue
		}
		we := AsWireError(err)
		if we == nil || we.Code != c.code {
			t.Errorf("bad[%d] %s=%s: code=%v want %d (err=%v)", i, c.key, c.value, codeOf(err), c.code, err)
		}
	}

	// RRQ tsize within int64 is accepted (server reports real size in OACK).
	if _, err := ValidateOptions([]Option{{Key: "tsize", Value: "2048"}}, base(), false); err != nil {
		t.Errorf("RRQ tsize=2048 should be accepted: %v", err)
	}

	// Window burst amplification cap: 1428 * 64 > 4096-byte burst policy.
	pol := base()
	_, err := ValidateOptions([]Option{
		{Key: "blksize", Value: "1428"},
		{Key: "windowsize", Value: "64"},
	}, pol, false)
	if err == nil {
		t.Error("oversized window burst must be rejected")
	} else if we := AsWireError(err); we == nil || we.Code != ErrCodeBadOption {
		t.Errorf("burst rejection code = %v", codeOf(err))
	}

	// Boundary legal values.
	pol = base()
	if _, err := ValidateOptions([]Option{{Key: "blksize", Value: "8"}}, pol, false); err != nil {
		t.Errorf("blksize=8 boundary rejected: %v", err)
	}
	if _, err := ValidateOptions([]Option{{Key: "blksize", Value: "4096"}}, pol, false); err != nil {
		t.Errorf("blksize=4096 policy boundary rejected: %v", err)
	}
	if _, err := ValidateOptions([]Option{{Key: "timeout", Value: "255"}}, func() Policy {
		p := base()
		p.MaxTimeoutSeconds = 255
		return p
	}(), false); err != nil {
		t.Errorf("timeout=255 hard boundary rejected: %v", err)
	}
}

func codeOf(err error) uint16 {
	if we := AsWireError(err); we != nil {
		return we.Code
	}
	return 999
}

func TestAmplificationGuard(t *testing.T) {
	g := AmplificationGuard{MaxRatio: 10}
	if err := g.Check(100, 1000); err != nil {
		t.Errorf("exact ratio boundary should pass: %v", err)
	}
	err := g.Check(100, 1001)
	var av *AmplificationViolation
	if !errors.As(err, &av) {
		t.Fatalf("want AmplificationViolation, got %T: %v", err, err)
	}
	if av.Ratio <= 10 {
		t.Errorf("ratio = %v", av.Ratio)
	}

	// Classic TFTP reflection shape: 4-byte ACK -> 65468-byte DATA.
	big := AmplificationGuard{MaxRatio: 64}
	if err := big.Check(4, 4+HardMaxBlkSize); err == nil {
		t.Error("65468/4 amplification must violate ratio 64")
	}

	// Disabled guard never blocks.
	off := AmplificationGuard{MaxRatio: 0}
	if err := off.Check(1, 65535); err != nil {
		t.Errorf("disabled guard error: %v", err)
	}

	// Zero-length request cannot be measured.
	if err := g.Check(0, 10); err == nil {
		t.Error("zero request length must error")
	}
}
