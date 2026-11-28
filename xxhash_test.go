package xdsbalancer

import "testing"

func TestXXHash64KnownVectors(t *testing.T) {
	t.Parallel()
	tests := []struct {
		input string
		want  uint64
	}{
		{"", 0xef46db3751d8e999},
		{"a", 0xd24ec4f1a98c6e5b},
		{"abc", 0x44bc2cf5ad770999},
		{"hello", 0x26c7827d889f6da3},
		{"0123456789abcdef0123456789abcdef", 0x642a94958e71e6c5},
		{"The quick brown fox jumps over the lazy dog", 0x0b242d361fda71bc},
	}
	for _, test := range tests {
		if got := XXHash64String(test.input); got != test.want {
			t.Fatalf("XXHash64(%q) = %#x, want %#x", test.input, got, test.want)
		}
	}
	if got := XXHash64Seed([]byte("abc"), 12345); got != 0x01700e64f6f23509 {
		t.Fatalf("seeded XXHash64 = %#x, want %#x", got, uint64(0x01700e64f6f23509))
	}
	if got := XXHash64Seed([]byte("0123456789abcdef0123456789abcdef"), 12345); got != 0x4eb293ed828e62d4 {
		t.Fatalf("seeded long XXHash64 = %#x, want %#x", got, uint64(0x4eb293ed828e62d4))
	}
}
