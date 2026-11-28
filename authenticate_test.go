package mailauth

import (
	"crypto"
	"testing"
	"time"
)

func TestAuthenticateValidDKIMPassesDMARC(t *testing.T) {
	now := time.Unix(1_700_000_000, 0)
	raw, key := signTestMessage(t, []string{
		"From: Alice <alice@example.com>",
		"Subject: Quarterly report",
	}, "Approved.\r\n", signingConfig{
		HeaderCanonicalization: CanonicalizationRelaxed,
		BodyCanonicalization:   CanonicalizationRelaxed,
		Domain:                 "example.com",
		Selector:               "sel1",
		SignedHeaders:          []string{"from", "subject"},
	})
	record, err := ParseDMARCRecord("v=DMARC1; p=reject; adkim=s")
	if err != nil {
		t.Fatal(err)
	}
	result, err := Authenticate(raw, AuthenticateOptions{
		Now:         now,
		DMARC:       record,
		KeyResolver: MapKeyResolver(map[string]crypto.PublicKey{"example.com/sel1": key}),
	})
	if err != nil {
		t.Fatal(err)
	}
	if result.Action != ActionPass || !result.DMARC.DKIMAligned {
		t.Fatalf("expected aligned DKIM pass: %#v", result)
	}
}

func TestAuthenticateAlignedSPFPassesWithoutDKIM(t *testing.T) {
	raw := []byte("From: Alice <alice@example.com>\r\nSubject: Hello\r\n\r\nbody\r\n")
	record, err := ParseDMARCRecord("v=DMARC1; p=reject; aspf=s")
	if err != nil {
		t.Fatal(err)
	}
	result, err := Authenticate(raw, AuthenticateOptions{
		DMARC: record,
		SPF:   SPFResult{MailFromDomain: "example.com", Result: SPFPass},
	})
	if err != nil {
		t.Fatal(err)
	}
	if result.Action != ActionPass || !result.DMARC.SPFAligned {
		t.Fatalf("expected aligned SPF pass: %#v", result)
	}
}

func TestAuthenticateNoDMARCRecordReturnsNone(t *testing.T) {
	now := time.Unix(1_700_000_000, 0)
	raw, key := signTestMessage(t, []string{
		"From: Alice <alice@example.com>",
		"Subject: Hello",
	}, "body\r\n", signingConfig{
		Domain:        "example.com",
		Selector:      "sel1",
		SignedHeaders: []string{"from", "subject"},
	})
	result, err := Authenticate(raw, AuthenticateOptions{
		Now:         now,
		KeyResolver: MapKeyResolver(map[string]crypto.PublicKey{"example.com/sel1": key}),
	})
	if err != nil {
		t.Fatal(err)
	}
	if result.Action != ActionNone {
		t.Fatalf("no DMARC record action = %s, want none", result.Action)
	}
	if !result.DMARC.Authenticated {
		t.Fatal("aligned DKIM should still be recorded as authenticated")
	}
}

func TestAuthenticateDuplicateSingletonForcesReject(t *testing.T) {
	raw := []byte(
		"From: Alice <alice@example.com>\r\n" +
			"Subject: Legitimate\r\n" +
			"Subject: Urgent\r\n" +
			"\r\n" +
			"body\r\n",
	)
	record, err := ParseDMARCRecord("v=DMARC1; p=none")
	if err != nil {
		t.Fatal(err)
	}
	result, err := Authenticate(raw, AuthenticateOptions{DMARC: record})
	if err != nil {
		t.Fatal(err)
	}
	if result.Action != ActionReject {
		t.Fatalf("duplicate Subject action = %s, want reject", result.Action)
	}
}

func TestAuthenticateMalformedWireMessage(t *testing.T) {
	result, err := Authenticate([]byte("From: a@example.com\nSubject: x\r\n\r\n"), AuthenticateOptions{})
	if err == nil {
		t.Fatal("expected parse error")
	}
	if result == nil || result.Action != ActionReject {
		t.Fatalf("malformed message did not produce reject result: %#v", result)
	}
}
