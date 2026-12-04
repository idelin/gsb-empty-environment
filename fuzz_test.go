package nar_test

import (
	"testing"

	nar "formal.local/w05-cba026c175"
)

// FuzzValidate hammers the parser with arbitrary bytes to guarantee it never
// panics and always reports rejections as *nar.Violation (fail-closed).
func FuzzValidate(f *testing.F) {
	f.Add(mustDecodeHex(f, goldenMinimalHex))
	f.Add(fullTree())
	f.Add([]byte(nil))
	f.Add([]byte{0x0d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00})
	f.Add([]byte("nix-archive-1"))
	f.Add([]byte("nix-archive-1\x00\x00\x00\xff"))

	f.Fuzz(func(t *testing.T, data []byte) {
		report, err := nar.ValidateBytes(data)
		if err != nil {
			if _, ok := nar.AsViolation(err); !ok {
				t.Fatalf("malformed input produced non-Violation error %T: %v", err, err)
			}
			return
		}
		if report == nil || report.Root == nil {
			t.Fatal("successful validation returned nil report/root")
		}
		if report.Consumed < 0 || report.Consumed > int64(len(data)) {
			t.Fatalf("Consumed=%d out of range for %d input bytes", report.Consumed, len(data))
		}
	})
}
