package mailauth

import (
	"bytes"
	"strings"
	"testing"
)

func TestParseMessagePreservesFoldedHeadersAndBodyBytes(t *testing.T) {
	raw := []byte(
		"From: Alice Example\r\n" +
			" <alice@example.com>\r\n" +
			"Subject: Quarterly\r\n" +
			" review\r\n" +
			"X-Trace: one\r\n" +
			"\r\n" +
			"Body line one\r\n" +
			"Body line two\r\n",
	)
	message := mustParseMessage(t, raw)
	if len(message.Headers) != 3 {
		t.Fatalf("got %d headers, want 3", len(message.Headers))
	}
	if message.Headers[0].Name != "from" || message.Headers[1].Name != "subject" || message.Headers[2].Name != "x-trace" {
		t.Fatalf("header order was not preserved: %#v", message.Headers)
	}
	if got, want := message.Headers[1].Value, "Quarterly review"; got != want {
		t.Fatalf("unfolded Subject = %q, want %q", got, want)
	}
	if !bytes.Contains(message.Headers[0].Raw, []byte("\r\n <alice@example.com>\r\n")) {
		t.Fatal("folded raw bytes were rewritten")
	}
	if got, want := string(message.Body), "Body line one\r\nBody line two\r\n"; got != want {
		t.Fatalf("body = %q, want %q", got, want)
	}
	if len(message.HeaderRaw) != len(raw)-len(message.Body)-2 {
		t.Fatalf("header/body split is not lossless: header=%d body=%d total=%d", len(message.HeaderRaw), len(message.Body), len(raw))
	}
}

func TestParseMessageRejectsBareLFInHeader(t *testing.T) {
	raw := []byte("From: alice@example.com\nSubject: x\r\n\r\nbody")
	_, err := ParseMessage(raw)
	if err == nil {
		t.Fatal("expected bare LF parse error")
	}
	var parseErr *ParseError
	if !strings.Contains(err.Error(), "CRLF") && !strings.Contains(err.Error(), "bare") {
		t.Fatalf("unexpected error: %v", err)
	}
	if typed, ok := err.(*ParseError); ok {
		parseErr = typed
	}
	if parseErr == nil {
		t.Fatalf("error is not *ParseError: %T", err)
	}
}

func TestAuditRejectsDuplicateAndConfusedFrom(t *testing.T) {
	tests := []struct {
		name     string
		raw      string
		wantCode string
	}{
		{
			name: "duplicate From",
			raw: "From: Eve <eve@evil.example>\r\n" +
				"From: Alice <alice@example.com>\r\n" +
				"Subject: invoice\r\n\r\nbody",
			wantCode: CodeDuplicateFromHeader,
		},
		{
			name: "multiple mailboxes in From",
			raw: "From: Alice <alice@example.com>, Bob <bob@example.com>\r\n" +
				"Subject: invoice\r\n\r\nbody",
			wantCode: CodeMultipleFromAddresses,
		},
		{
			name: "display name contains address",
			raw: "From: \"victim@example.com\" <attacker@evil.example>\r\n" +
				"Subject: invoice\r\n\r\nbody",
			wantCode: CodeFromDisplayNameConfusion,
		},
		{
			name: "comment contains address",
			raw: "From: victim@example.com (attacker@evil.example)\r\n" +
				"Subject: invoice\r\n\r\nbody",
			wantCode: CodeFromCommentConfusion,
		},
		{
			name: "empty quoted display name",
			raw: "From: \"\" <alice@example.com>\r\n" +
				"Subject: invoice\r\n\r\nbody",
			wantCode: CodeFromDisplayNameConfusion,
		},
		{
			name: "group syntax",
			raw: "From: Team: alice@example.com;\r\n" +
				"Subject: invoice\r\n\r\nbody",
			wantCode: CodeInvalidFromHeader,
		},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			message := mustParseMessage(t, []byte(tt.raw))
			audit := message.Audit()
			if audit.Valid {
				t.Fatal("message unexpectedly passed audit")
			}
			if !hasFindingCode(audit.Findings, tt.wantCode) {
				t.Fatalf("missing finding %s in %#v", tt.wantCode, audit.Findings)
			}
		})
	}
}

func TestAuditAcceptsSingleValidFrom(t *testing.T) {
	raw := []byte("From: Alice Example <alice@example.com>\r\nSubject: hello\r\n\r\nbody")
	message := mustParseMessage(t, raw)
	audit := message.Audit()
	if !audit.Valid {
		t.Fatalf("valid message failed audit: %#v", audit.Findings)
	}
	if audit.FromDomain != "example.com" {
		t.Fatalf("FromDomain = %q, want example.com", audit.FromDomain)
	}
}
