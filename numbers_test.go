package stirshaken_test

import (
	"errors"
	"testing"

	ss "formal.local/w06-72f8f163b9"
)

func TestNormalizeNumber(t *testing.T) {
	cases := []struct {
		name string
		in   string
		want string
	}{
		{"plain digits", "14155550100", "14155550100"},
		{"leading plus", "+14155550100", "14155550100"},
		{"international china", "+86 138 0013 8000", "8613800138000"},
		{"dashes and dots", "+1-415-555-0100", "14155550100"},
		{"parentheses", "(415) 555-0100", "4155550100"},
		{"spaces tabs", "  +1\t415\t555\t0100  ", "14155550100"},
		{"single digit", "5", "5"},
		{"fifteen digits", "123456789012345", "123456789012345"},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			got, err := ss.NormalizeNumber(tc.in)
			if err != nil {
				t.Fatalf("NormalizeNumber(%q) unexpected error: %v", tc.in, err)
			}
			if got != tc.want {
				t.Fatalf("NormalizeNumber(%q) = %q, want %q", tc.in, got, tc.want)
			}
		})
	}
}

func TestNormalizeNumberRejects(t *testing.T) {
	bad := []string{
		"",
		"   ",
		"+",
		"12a45",
		"1415555010*",
		"1415555010#",
		"abcdefghijklmno",
		"1234567890123456", // 16 digits
		"+1+4155550100",    // plus not at start
		"1.41555501e9",
	}
	for _, in := range bad {
		if _, err := ss.NormalizeNumber(in); err == nil {
			t.Fatalf("NormalizeNumber(%q) expected error", in)
		} else if !errors.Is(err, ss.ErrInvalidNumber) {
			t.Fatalf("NormalizeNumber(%q) error = %v, want ErrInvalidNumber", in, err)
		}
	}
}

func TestExtractSIPNumber(t *testing.T) {
	cases := []struct {
		name   string
		header string
		want   string
	}{
		{
			"bracketed sip with display name",
			`"Alice" <sip:+1-415-555-0100@example.com>;tag=xyz`,
			"14155550100",
		},
		{
			"bare sip uri",
			`sip:8613800138000@trunk.example.net;user=phone`,
			"8613800138000",
		},
		{
			"tel uri with params",
			`<tel:+14155550101;phone-context=example.com>`,
			"14155550101",
		},
		{
			"sips scheme",
			`SIPS:+8613900139000@example.net`,
			"8613900139000",
		},
		{
			"uri without host",
			`sip:14155550100`,
			"14155550100",
		},
		{
			"display name then bare uri",
			`Bob <sip:14155550102@example.com>`,
			"14155550102",
		},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			got, err := ss.ExtractSIPNumber(tc.header)
			if err != nil {
				t.Fatalf("ExtractSIPNumber(%q): %v", tc.header, err)
			}
			if got != tc.want {
				t.Fatalf("ExtractSIPNumber(%q) = %q, want %q", tc.header, got, tc.want)
			}
		})
	}
}

func TestExtractSIPNumberRejects(t *testing.T) {
	bad := []string{
		"",
		`"Nobody" <mailto:a@b.com>`,
		`<sip:alice@example.com>`, // non-numeric user
		`<sip:+1234567890123456@example.com>`,
		`not a uri at all`,
	}
	for _, in := range bad {
		if _, err := ss.ExtractSIPNumber(in); err == nil {
			t.Fatalf("ExtractSIPNumber(%q) expected error", in)
		}
	}
}
