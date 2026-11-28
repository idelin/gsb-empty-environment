package mailauth

import "testing"

func passingDKIM(domain string) *DKIMResult {
	return &DKIMResult{
		Pass:   true,
		Status: DKIMStatusPass,
		Signature: &DKIMSignature{
			Domain:   domain,
			Selector: "s1",
		},
	}
}

func TestParseDMARCRecord(t *testing.T) {
	record, err := ParseDMARCRecord("v=DMARC1; p=reject; sp=quarantine; adkim=s; aspf=r; rua=mailto:dmarc@example.com")
	if err != nil {
		t.Fatal(err)
	}
	if record.Policy != DMARCPolicyReject {
		t.Fatalf("p = %q, want reject", record.Policy)
	}
	if record.SubdomainPolicy != DMARCPolicyQuarantine {
		t.Fatalf("sp = %q, want quarantine", record.SubdomainPolicy)
	}
	if record.DKIMAlignment != AlignmentStrict || record.SPFAlignment != AlignmentRelaxed {
		t.Fatalf("alignment = %s/%s", record.DKIMAlignment, record.SPFAlignment)
	}
}

func TestParseDMARCRecordRejectsMalformed(t *testing.T) {
	for _, raw := range []string{
		"p=none",
		"v=DMARC1",
		"v=DMARC1; p=bogus",
		"v=DMARC1; p=none; p=reject",
		"v=DMARC1; p=none; adkim=x",
	} {
		if _, err := ParseDMARCRecord(raw); err == nil {
			t.Fatalf("malformed record accepted: %q", raw)
		}
	}
}

func TestPublicSuffixOrganizationalDomain(t *testing.T) {
	tests := []struct {
		domain string
		org    string
	}{
		{"example.com", "example.com"},
		{"mail.example.com", "example.com"},
		{"a.b.example.com", "example.com"},
		{"example.co.uk", "example.co.uk"},
		{"a.b.example.co.uk", "example.co.uk"},
		{"com", "com"},
		{"co.uk", "co.uk"},
	}
	for _, tt := range tests {
		if got := OrganizationalDomain(tt.domain); got != tt.org {
			t.Fatalf("OrganizationalDomain(%q) = %q, want %q", tt.domain, got, tt.org)
		}
	}
}

func TestDMARCStrictAndRelaxedAlignmentBoundaries(t *testing.T) {
	tests := []struct {
		name string
		from string
		auth string
		mode AlignmentMode
		want bool
	}{
		{"strict exact", "example.com", "example.com", AlignmentStrict, true},
		{"strict case-insensitive", "Example.COM", "example.com", AlignmentStrict, true},
		{"strict rejects subdomain", "example.com", "mail.example.com", AlignmentStrict, false},
		{"relaxed accepts subdomain", "example.com", "mail.example.com", AlignmentRelaxed, true},
		{"relaxed accepts parent", "mail.example.com", "example.com", AlignmentRelaxed, true},
		{"relaxed sibling subdomains", "mail.example.com", "billing.example.com", AlignmentRelaxed, true},
		{"different organizations", "example.com", "example.net", AlignmentRelaxed, false},
		{"co.uk strict rejects subdomain", "example.co.uk", "mail.example.co.uk", AlignmentStrict, false},
		{"co.uk relaxed accepts subdomain", "example.co.uk", "mail.example.co.uk", AlignmentRelaxed, true},
		{"co.uk public suffix boundary", "example.co.uk", "example.com", AlignmentRelaxed, false},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			got := DomainsAligned(tt.from, tt.auth, tt.mode)
			if got != tt.want {
				t.Fatalf("DomainsAligned(%q, %q, %s) = %v, want %v", tt.from, tt.auth, tt.mode, got, tt.want)
			}
		})
	}
}

func TestDMARCSPFStrictAndRelaxedAlignment(t *testing.T) {
	strict, err := ParseDMARCRecord("v=DMARC1; p=reject; aspf=s; adkim=r")
	if err != nil {
		t.Fatal(err)
	}
	relaxed, err := ParseDMARCRecord("v=DMARC1; p=reject; aspf=r; adkim=r")
	if err != nil {
		t.Fatal(err)
	}

	strictEval := EvaluateDMARC(DMARCInput{
		FromDomain: "mail.example.com",
		Record:     strict,
		SPF:        SPFResult{MailFromDomain: "mail.example.com", Result: SPFPass},
	})
	if !strictEval.SPFAligned || strictEval.Action != ActionPass {
		t.Fatalf("strict SPF exact domain did not pass: %#v", strictEval)
	}

	strictSubEval := EvaluateDMARC(DMARCInput{
		FromDomain: "mail.example.com",
		Record:     strict,
		SPF:        SPFResult{MailFromDomain: "example.com", Result: SPFPass},
	})
	if strictSubEval.SPFAligned || strictSubEval.Action != ActionReject {
		t.Fatalf("strict SPF parent domain aligned unexpectedly: %#v", strictSubEval)
	}

	relaxedSubEval := EvaluateDMARC(DMARCInput{
		FromDomain: "mail.example.com",
		Record:     relaxed,
		SPF:        SPFResult{MailFromDomain: "example.com", Result: SPFPass},
	})
	if !relaxedSubEval.SPFAligned || relaxedSubEval.Action != ActionPass {
		t.Fatalf("relaxed SPF parent domain did not align: %#v", relaxedSubEval)
	}
}

func TestDMARCDKIMStrictAndRelaxedAlignment(t *testing.T) {
	strict, err := ParseDMARCRecord("v=DMARC1; p=reject; adkim=s; aspf=r")
	if err != nil {
		t.Fatal(err)
	}
	relaxed, err := ParseDMARCRecord("v=DMARC1; p=reject; adkim=r; aspf=r")
	if err != nil {
		t.Fatal(err)
	}

	strictEval := EvaluateDMARC(DMARCInput{
		FromDomain: "example.com",
		Record:     strict,
		DKIM:       []*DKIMResult{passingDKIM("mail.example.com")},
	})
	if strictEval.DKIMAligned || strictEval.Action != ActionReject {
		t.Fatalf("strict DKIM subdomain aligned unexpectedly: %#v", strictEval)
	}

	relaxedEval := EvaluateDMARC(DMARCInput{
		FromDomain: "example.com",
		Record:     relaxed,
		DKIM:       []*DKIMResult{passingDKIM("mail.example.com")},
	})
	if !relaxedEval.DKIMAligned || relaxedEval.Action != ActionPass {
		t.Fatalf("relaxed DKIM subdomain did not align: %#v", relaxedEval)
	}
}

func TestDMARCSubdomainPolicyAndNoneDisposition(t *testing.T) {
	record, err := ParseDMARCRecord("v=DMARC1; p=reject; sp=quarantine")
	if err != nil {
		t.Fatal(err)
	}
	subdomain := EvaluateDMARC(DMARCInput{FromDomain: "mail.example.com", Record: record})
	if subdomain.EffectivePolicy != DMARCPolicyQuarantine || subdomain.Action != ActionQuarantine {
		t.Fatalf("sp policy not applied: %#v", subdomain)
	}

	organizational := EvaluateDMARC(DMARCInput{FromDomain: "example.com", Record: record})
	if organizational.EffectivePolicy != DMARCPolicyReject || organizational.Action != ActionReject {
		t.Fatalf("p policy not applied to organizational domain: %#v", organizational)
	}

	noneRecord, err := ParseDMARCRecord("v=DMARC1; p=none")
	if err != nil {
		t.Fatal(err)
	}
	noneEval := EvaluateDMARC(DMARCInput{FromDomain: "example.com", Record: noneRecord})
	if noneEval.Action != ActionNone {
		t.Fatalf("p=none action = %s, want none", noneEval.Action)
	}
}

func TestDMARCPassesWhenAlignedSPFOrDKIMExists(t *testing.T) {
	record, err := ParseDMARCRecord("v=DMARC1; p=reject")
	if err != nil {
		t.Fatal(err)
	}
	spf := EvaluateDMARC(DMARCInput{
		FromDomain: "example.com",
		Record:     record,
		SPF:        SPFResult{MailFromDomain: "bounce@example.com", Result: SPFPass},
	})
	if spf.Action != ActionPass {
		t.Fatalf("aligned SPF did not pass: %#v", spf)
	}

	failedDKIM := &DKIMResult{
		Pass:      false,
		Status:    DKIMStatusFail,
		Signature: &DKIMSignature{Domain: "example.com"},
	}
	dkim := EvaluateDMARC(DMARCInput{
		FromDomain: "example.com",
		Record:     record,
		DKIM:       []*DKIMResult{failedDKIM, passingDKIM("example.com")},
	})
	if dkim.Action != ActionPass || !dkim.DKIMAligned {
		t.Fatalf("aligned passing DKIM did not pass: %#v", dkim)
	}
}

func TestDMARCWithoutRecordHasNoneDisposition(t *testing.T) {
	evaluation := EvaluateDMARC(DMARCInput{
		FromDomain: "example.com",
		SPF:        SPFResult{MailFromDomain: "example.com", Result: SPFPass},
	})
	if !evaluation.Authenticated || !evaluation.SPFAligned {
		t.Fatalf("alignment should still be reported: %#v", evaluation)
	}
	if evaluation.Action != ActionNone {
		t.Fatalf("no record action = %s, want none", evaluation.Action)
	}
	if !hasFindingCode(evaluation.Findings, CodeDMARCRecordMissing) {
		t.Fatalf("missing DMARC record finding absent: %#v", evaluation.Findings)
	}
}
