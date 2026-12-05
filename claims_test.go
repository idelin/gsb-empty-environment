package stirshaken_test

import (
	"strconv"
	"strings"
	"testing"

	ss "formal.local/w06-72f8f163b9"
)

func TestCanonicalClaimsKeyOrder(t *testing.T) {
	claims := testClaims(fixedNow(), ss.AttestFull, testOrigTN, testDestTN, testUUID)
	b, err := ss.CanonicalClaimsJSON(claims)
	if err != nil {
		t.Fatalf("canonical: %v", err)
	}
	got := string(b)
	want := `{"attest":"A","dest":{"tn":["` + testDestTN + `"]},"iat":` +
		strconv.FormatInt(fixedNow().Unix(), 10) + `,"orig":{"tn":"` + testOrigTN + `"},"origid":"` + testUUID + `"}`
	if got != want {
		t.Fatalf("canonical JSON mismatch\n got: %s\nwant: %s", got, want)
	}
	// Lexicographic order at top level must be attest,dest,iat,orig,origid.
	keys := []string{`"attest"`, `"dest"`, `"iat"`, `"orig"`, `"origid"`}
	last := -1
	for _, k := range keys {
		idx := strings.Index(got, k)
		if idx < 0 || idx < last {
			t.Fatalf("key order violation for %s in %s", k, got)
		}
		last = idx
	}
}

func TestDecodeClaimsHappy(t *testing.T) {
	raw := []byte(`{"attest":"B","orig":{"tn":"+1-415-555-0100"},"dest":{"tn":["14155550101","+14155550102"]},"iat":1443208345,"origid":"123e4567-e89b-12d3-a456-426655440000"}`)
	c, err := ss.DecodeClaims(raw)
	if err != nil {
		t.Fatalf("DecodeClaims: %v", err)
	}
	if c.Attest != "B" || c.Iat != 1443208345 || c.OrigID != testUUID {
		t.Fatalf("unexpected claims: %+v", c)
	}
	nc, err := ss.NormalizeClaims(c)
	if err != nil {
		t.Fatalf("NormalizeClaims: %v", err)
	}
	if nc.Orig.TN != "14155550100" || len(nc.Dest.TN) != 2 || nc.Dest.TN[1] != "14155550102" {
		t.Fatalf("normalized claims wrong: %+v", nc)
	}
}

func TestDecodeClaimsRejectsAmbiguity(t *testing.T) {
	cases := map[string]string{
		"duplicate top-level iat": `{"attest":"A","orig":{"tn":"1"},"dest":{"tn":["2"]},"iat":1,"iat":2,"origid":"123e4567-e89b-12d3-a456-426655440000"}`,
		"duplicate nested tn":     `{"attest":"A","orig":{"tn":"1","tn":"2"},"dest":{"tn":["2"]},"iat":1,"origid":"123e4567-e89b-12d3-a456-426655440000"}`,
		"duplicate dest key":      `{"attest":"A","orig":{"tn":"1"},"dest":{"tn":["2"],"tn":["3"]},"iat":1,"origid":"123e4567-e89b-12d3-a456-426655440000"}`,
		"iat scientific notation": `{"attest":"A","orig":{"tn":"1"},"dest":{"tn":["2"]},"iat":1.443208345e9,"origid":"123e4567-e89b-12d3-a456-426655440000"}`,
		"iat fractional":          `{"attest":"A","orig":{"tn":"1"},"dest":{"tn":["2"]},"iat":1443208345.0,"origid":"123e4567-e89b-12d3-a456-426655440000"}`,
		"iat as string":           `{"attest":"A","orig":{"tn":"1"},"dest":{"tn":["2"]},"iat":"1443208345","origid":"123e4567-e89b-12d3-a456-426655440000"}`,
		"iat leading zero":        `{"attest":"A","orig":{"tn":"1"},"dest":{"tn":["2"]},"iat":0123,"origid":"123e4567-e89b-12d3-a456-426655440000"}`,
		"unknown top field":       `{"attest":"A","orig":{"tn":"1"},"dest":{"tn":["2"]},"iat":1,"origid":"123e4567-e89b-12d3-a456-426655440000","extra":1}`,
		"unknown nested orig":     `{"attest":"A","orig":{"tn":"1","uri":"sip:x@y"},"dest":{"tn":["2"]},"iat":1,"origid":"123e4567-e89b-12d3-a456-426655440000"}`,
		"orig as array":           `{"attest":"A","orig":["1"],"dest":{"tn":["2"]},"iat":1,"origid":"123e4567-e89b-12d3-a456-426655440000"}`,
		"dest tn as string":       `{"attest":"A","orig":{"tn":"1"},"dest":{"tn":"2"},"iat":1,"origid":"123e4567-e89b-12d3-a456-426655440000"}`,
		"empty dest array":        `{"attest":"A","orig":{"tn":"1"},"dest":{"tn":[]},"iat":1,"origid":"123e4567-e89b-12d3-a456-426655440000"}`,
		"bad attest":              `{"attest":"D","orig":{"tn":"1"},"dest":{"tn":["2"]},"iat":1,"origid":"123e4567-e89b-12d3-a456-426655440000"}`,
		"missing attest":          `{"orig":{"tn":"1"},"dest":{"tn":["2"]},"iat":1,"origid":"123e4567-e89b-12d3-a456-426655440000"}`,
		"bad origid":              `{"attest":"A","orig":{"tn":"1"},"dest":{"tn":["2"]},"iat":1,"origid":"not-a-uuid"}`,
		"payload array":           `[1,2,3]`,
		"payload null":            `null`,
		"trailing garbage":        `{"attest":"A","orig":{"tn":"1"},"dest":{"tn":["2"]},"iat":1,"origid":"123e4567-e89b-12d3-a456-426655440000"} junk`,
	}
	for name, raw := range cases {
		t.Run(name, func(t *testing.T) {
			if _, err := ss.DecodeClaims([]byte(raw)); err == nil {
				t.Fatalf("expected DecodeClaims to reject %s", name)
			}
		})
	}
}

func TestValidUUIDAndAttest(t *testing.T) {
	if !ss.ValidUUID(testUUID) || !ss.ValidUUID(testUUID2) {
		t.Fatal("canonical UUIDs should validate")
	}
	for _, bad := range []string{"", "123e4567-e89b-12d3-a456-42665544000", "123e4567e89b12d3a456426655440000", "urn:uuid:123e4567-e89b-12d3-a456-426655440000"} {
		if ss.ValidUUID(bad) {
			t.Fatalf("ValidUUID(%q) = true, want false", bad)
		}
	}
	for _, a := range []string{"A", "B", "C"} {
		if !ss.ValidAttestation(a) {
			t.Fatalf("attest %q should be valid", a)
		}
	}
	for _, a := range []string{"a", "D", "", "AA"} {
		if ss.ValidAttestation(a) {
			t.Fatalf("attest %q should be invalid", a)
		}
	}
}

func TestParseSIPDate(t *testing.T) {
	now := fixedNow()
	got, err := ss.ParseSIPDate(sipDate(now))
	if err != nil {
		t.Fatalf("ParseSIPDate: %v", err)
	}
	if !got.Equal(now) {
		t.Fatalf("parsed date %v != %v", got, now)
	}
	if _, err := ss.ParseSIPDate("not a date"); err == nil {
		t.Fatal("expected error for bad Date")
	}
}

func TestReconstructCompactPayload(t *testing.T) {
	now := fixedNow()
	raw, err := ss.ReconstructCompactPayload(sipFrom(testOrigTN), sipTo(testDestTN), sipDate(now))
	if err != nil {
		t.Fatalf("ReconstructCompactPayload: %v", err)
	}
	want := `{"dest":{"tn":["` + testDestTN + `"]},"iat":` + strconv.FormatInt(now.Unix(), 10) +
		`,"orig":{"tn":"` + testOrigTN + `"}}`
	if string(raw) != want {
		t.Fatalf("reconstructed payload\n got: %s\nwant: %s", raw, want)
	}
	c, err := ss.DecodeCompactClaims(raw)
	if err != nil {
		t.Fatalf("DecodeCompactClaims: %v", err)
	}
	if !c.Compact || c.Orig.TN != testOrigTN || len(c.Dest.TN) != 1 || c.Dest.TN[0] != testDestTN || c.Iat != now.Unix() {
		t.Fatalf("compact claims wrong: %+v", c)
	}

	if _, err := ss.ReconstructCompactPayload(sipFrom(testOrigTN), sipTo(testDestTN), "bad-date"); err == nil {
		t.Fatal("expected reconstruction to fail on bad Date")
	}
}
