package mailauth

import (
	"bytes"
	"testing"
)

func TestCanonicalizeBodySimpleAndRelaxedBoundaries(t *testing.T) {
	tests := []struct {
		name string
		body string
		mode Canonicalization
		want string
	}{
		{"simple empty body", "", CanonicalizationSimple, "\r\n"},
		{"relaxed empty body", "", CanonicalizationRelaxed, ""},
		{"simple empty lines only", "\r\n\r\n", CanonicalizationSimple, "\r\n"},
		{"relaxed empty lines only", "\r\n\r\n", CanonicalizationRelaxed, ""},
		{"simple missing final CRLF", "test", CanonicalizationSimple, "test\r\n"},
		{"relaxed missing final CRLF", "test", CanonicalizationRelaxed, "test\r\n"},
		{"simple trailing empties collapse", "test\r\n\r\n\r\n", CanonicalizationSimple, "test\r\n"},
		{"relaxed trailing blanks removed", "test\r\n \t\r\n\r\n", CanonicalizationRelaxed, "test\r\n"},
		{"relaxed WSP collapse", "a  \t b \t c  \r\n", CanonicalizationRelaxed, "a b c\r\n"},
		{"simple preserves WSP", "a  \t b \t c  \r\n", CanonicalizationSimple, "a  \t b \t c  \r\n"},
		{"relaxed internal blank line", "one\r\n\r\n two  \r\n\r\n", CanonicalizationRelaxed, "one\r\n\r\n two\r\n"},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			got, err := CanonicalizeBody([]byte(tt.body), tt.mode)
			if err != nil {
				t.Fatalf("canonicalize: %v", err)
			}
			if string(got) != tt.want {
				t.Fatalf("canonical body = %q, want %q", got, tt.want)
			}
		})
	}
}

func TestCanonicalizeHeaderSimpleAndRelaxed(t *testing.T) {
	message := mustParseMessage(t, []byte(
		"Subject:   Quarterly\r\n"+
			"\t review  \r\n"+
			"From: Alice <alice@example.com>\r\n"+
			"\r\n",
	))
	simple, err := CanonicalizeHeader(&message.Headers[0], CanonicalizationSimple)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(simple, message.Headers[0].Raw) {
		t.Fatalf("simple header bytes changed:\n%q\n%q", simple, message.Headers[0].Raw)
	}
	relaxed, err := CanonicalizeHeader(&message.Headers[0], CanonicalizationRelaxed)
	if err != nil {
		t.Fatal(err)
	}
	if got, want := string(relaxed), "subject:Quarterly review\r\n"; got != want {
		t.Fatalf("relaxed header = %q, want %q", got, want)
	}
}

func TestHeaderWithEmptyBTagPreservesOtherTags(t *testing.T) {
	message := mustParseMessage(t, []byte(
		"DKIM-Signature: v=1; a=rsa-sha256; d=example.com; s=s1;\r\n"+
			" bh=AAAA; b=BBBB\r\n"+
			"\r\n",
	))
	raw, err := headerWithEmptyBTag(message.Headers[0].Raw)
	if err != nil {
		t.Fatal(err)
	}
	if bytes.Contains(raw, []byte("BBBB")) {
		t.Fatalf("b= value was not blanked: %q", raw)
	}
	if !bytes.Contains(raw, []byte("bh=AAAA")) {
		t.Fatalf("bh= value was altered: %q", raw)
	}
	if !bytes.Contains(raw, []byte("b=")) {
		t.Fatalf("b= tag disappeared: %q", raw)
	}
}
