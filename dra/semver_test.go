package dra

import "testing"

func TestParseSemver(t *testing.T) {
	tests := []struct {
		in   string
		want string
		ok   bool
	}{
		{in: "1.2.3", want: "1.2.3", ok: true},
		{in: "v1.2.3", want: "1.2.3", ok: true},
		{in: "1.2", want: "1.2.0", ok: true},
		{in: "1", want: "1.0.0", ok: true},
		{in: "1.2.3-alpha.1+build.5", want: "1.2.3-alpha.1+build.5", ok: true},
		{in: "1.2.3+001", want: "1.2.3+001", ok: true},
		{in: "01.2.3", ok: false},
		{in: "1.02.3", ok: false},
		{in: "1.2.3-01", ok: false},
		{in: "1.2.3.4", ok: false},
		{in: "1.2.3-", ok: false},
		{in: "1.2.3+", ok: false},
		{in: "a.b.c", ok: false},
		{in: "", ok: false},
	}
	for _, tt := range tests {
		t.Run(tt.in, func(t *testing.T) {
			got, err := ParseSemver(tt.in)
			if tt.ok && err != nil {
				t.Fatalf("ParseSemver(%q) error: %v", tt.in, err)
			}
			if !tt.ok {
				if err == nil {
					t.Fatalf("ParseSemver(%q) succeeded, want error", tt.in)
				}
				return
			}
			if got.String() != tt.want {
				t.Fatalf("ParseSemver(%q) = %q, want %q", tt.in, got.String(), tt.want)
			}
		})
	}
}

func TestVersionCompare(t *testing.T) {
	tests := []struct {
		a, b string
		want int
	}{
		{a: "1.0.0", b: "2.0.0", want: -1},
		{a: "2.0.0", b: "2.0.0", want: 0},
		{a: "1.0.0-alpha", b: "1.0.0", want: -1},
		{a: "1.0.0-alpha.1", b: "1.0.0-alpha.beta", want: -1},
		{a: "1.0.0-beta.2", b: "1.0.0-beta.11", want: -1},
		{a: "1.0.0-rc.1+aaa", b: "1.0.0-rc.1+zzz", want: 0},
		{a: "1.2", b: "1.2.0", want: 0},
		{a: "1.10.0", b: "1.9.9", want: 1},
	}
	for _, tt := range tests {
		t.Run(tt.a+"_"+tt.b, func(t *testing.T) {
			got, err := CompareSemver(tt.a, tt.b)
			if err != nil {
				t.Fatalf("CompareSemver(%q, %q) error: %v", tt.a, tt.b, err)
			}
			if got != tt.want {
				t.Fatalf("CompareSemver(%q, %q) = %d, want %d", tt.a, tt.b, got, tt.want)
			}
		})
	}
}

func TestCompareSemverInvalid(t *testing.T) {
	if _, err := CompareSemver("nope", "1.0.0"); err == nil {
		t.Fatal("expected error for invalid semver")
	}
}
