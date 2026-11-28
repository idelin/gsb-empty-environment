package ldapguard

import (
	"errors"
	"testing"
)

func TestNormalizeHexEscapeAndCase(t *testing.T) {
	// The canonical attack: CN=\41dmin , OU=sec must normalize to the
	// same form as cn=Admin,ou=Sec.
	got, err := NormalizeDN(`CN=\41dmin , OU=sec`)
	if err != nil {
		t.Fatalf("NormalizeDN: %v", err)
	}
	want := "cn=admin,ou=sec"
	if got != want {
		t.Fatalf("canonical = %q, want %q", got, want)
	}
}

func TestNormalizeMultiValuedRDNOrder(t *testing.T) {
	a, err := NormalizeDN("OU=Sales+CN=J. Smith,DC=example,DC=com")
	if err != nil {
		t.Fatalf("NormalizeDN: %v", err)
	}
	b, err := NormalizeDN(`cn=J. Smith+ou=sales,dc=example,dc=com`)
	if err != nil {
		t.Fatalf("NormalizeDN: %v", err)
	}
	if a != b {
		t.Fatalf("multi-valued RDN canonical mismatch: %q vs %q", a, b)
	}
}

func TestNormalizeEscapesAndQuotedValues(t *testing.T) {
	tests := []struct{ in, want string }{
		{`cn=Alice\, Inc.,ou=corp`, "cn=alice, inc.,ou=corp"},
		{`cn="  padded  ",ou=corp`, "cn=  padded  ,ou=corp"},
		{`cn=trail\ ,ou=corp`, "cn=trail ,ou=corp"},
		{`cn=plus\+sign,ou=corp`, "cn=plus+sign,ou=corp"},
		{`cn=\E4\B8\AD,ou=corp`, "cn=中,ou=corp"},
		{`2.5.4.3=alice,ou=corp`, "cn=alice,ou=corp"},
		{"", ""},
	}
	for _, tc := range tests {
		got, err := NormalizeDN(tc.in)
		if err != nil {
			t.Fatalf("NormalizeDN(%q): %v", tc.in, err)
		}
		if got != tc.want {
			t.Errorf("NormalizeDN(%q) = %q, want %q", tc.in, got, tc.want)
		}
	}
}

func TestRejectMalformedDNs(t *testing.T) {
	for _, in := range []string{
		`cn=\4`,            // truncated hex escape
		`cn=\4g`,           // invalid hex digit
		`cn=\x41`,          // invalid escape character
		`cn=alice,`,        // trailing comma
		`cn=alice+`,        // trailing plus
		`cn"=alice`,        // invalid attribute type
		`cn="unterminated`, // unterminated quote
		`1..2=x`,           // malformed numericoid
	} {
		if _, err := ParseDN(in); !errors.Is(err, ErrInvalidDN) {
			t.Errorf("ParseDN(%q) err = %v, want ErrInvalidDN", in, err)
		}
	}
}

func TestDNIsWithinSubtree(t *testing.T) {
	mustParse := func(s string) *DN {
		dn, err := ParseDN(s)
		if err != nil {
			t.Fatalf("ParseDN(%q): %v", s, err)
		}
		return dn
	}
	base := mustParse("ou=sec,dc=corp,dc=local")
	if !mustParse(`CN=\41dmin,OU=sec,DC=corp,DC=local`).IsWithin(base) {
		t.Error("hex-escaped child DN not recognized as within subtree")
	}
	if !mustParse("ou=sec,dc=corp,dc=local").IsWithin(base) {
		t.Error("base DN itself should be within its own subtree")
	}
	if mustParse("cn=admin,ou=other,dc=corp,dc=local").IsWithin(base) {
		t.Error("sibling subtree wrongly reported as within")
	}
	if mustParse("ou=sec").IsWithin(base) {
		t.Error("shorter DN wrongly reported as within")
	}
	if !mustParse("cn=anything").IsWithin(mustParse("")) {
		t.Error("root DSE should contain every DN")
	}
}

func TestMultiValuedRDNEquality(t *testing.T) {
	a, err := ParseDN(`CN=Admin+OU=Sec,DC=corp`)
	if err != nil {
		t.Fatalf("ParseDN: %v", err)
	}
	b, err := ParseDN(`ou=\53ec+cn=\41dmin,dc=corp`)
	if err != nil {
		t.Fatalf("ParseDN: %v", err)
	}
	if !a.Equal(b) {
		t.Fatalf("reordered multi-valued RDNs should be equal: %q vs %q", a.Canonical(), b.Canonical())
	}
}
