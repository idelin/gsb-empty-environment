package mailauth

import (
	"bytes"
	"crypto"
	"strings"
	"testing"
	"time"
)

func TestDKIMValidRSAAndEd25519CanonicalizationModes(t *testing.T) {
	now := time.Unix(1_700_000_000, 0)
	headers := []string{
		"From: Alice Example <alice@example.com>",
		"To: Bob <bob@example.net>",
		"Subject: Quarterly  report",
		" folded continuation",
	}
	body := "Approved payment details.  \r\n\r\nThe end. \t\r\n\r\n"
	tests := []struct {
		name        string
		alg         string
		headerCanon Canonicalization
		bodyCanon   Canonicalization
	}{
		{"RSA simple/simple", AlgorithmRSASHA256, CanonicalizationSimple, CanonicalizationSimple},
		{"RSA relaxed/relaxed", AlgorithmRSASHA256, CanonicalizationRelaxed, CanonicalizationRelaxed},
		{"RSA simple/relaxed", AlgorithmRSASHA256, CanonicalizationSimple, CanonicalizationRelaxed},
		{"Ed25519 relaxed/relaxed", AlgorithmEd25519SHA256, CanonicalizationRelaxed, CanonicalizationRelaxed},
		{"Ed25519 simple/simple", AlgorithmEd25519SHA256, CanonicalizationSimple, CanonicalizationSimple},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			timestamp := now.Unix() - 60
			expiration := now.Unix() + 3600
			raw, key := signTestMessage(t, headers, body, signingConfig{
				Algorithm:              tt.alg,
				HeaderCanonicalization: tt.headerCanon,
				BodyCanonicalization:   tt.bodyCanon,
				Domain:                 "example.com",
				Selector:               "sel1",
				SignedHeaders:          []string{"from", "to", "subject"},
				Timestamp:              &timestamp,
				Expiration:             &expiration,
			})
			message := mustParseMessage(t, raw)
			result := VerifyDKIM(message, dkimFieldIndex(t, message), key, now)
			if !result.Pass || !result.BodyHashValid || !result.SignatureValid {
				t.Fatalf("valid signature failed: status=%s body=%v sig=%v findings=%#v",
					result.Status, result.BodyHashValid, result.SignatureValid, result.Findings)
			}
			if result.Status != DKIMStatusPass || !result.Trusted {
				t.Fatalf("unexpected policy status: %#v", result)
			}
			if len(result.AttackCodes) != 0 {
				t.Fatalf("unexpected attacks: %v", result.AttackCodes)
			}
		})
	}
}

func TestDKIMTamperedBodyAndHeaderFail(t *testing.T) {
	now := time.Unix(1_700_000_000, 0)
	headers := []string{
		"From: Alice Example <alice@example.com>",
		"To: Bob <bob@example.net>",
		"Subject: Approved",
	}
	body := "Approved payment details.\r\n"
	raw, key := signTestMessage(t, headers, body, signingConfig{
		HeaderCanonicalization: CanonicalizationRelaxed,
		BodyCanonicalization:   CanonicalizationRelaxed,
	})

	t.Run("body tamper", func(t *testing.T) {
		tampered := bytes.Replace(raw, []byte("Approved payment details."), []byte("Attacker payment details."), 1)
		message := mustParseMessage(t, tampered)
		result := VerifyDKIM(message, dkimFieldIndex(t, message), key, now)
		if result.Pass || result.BodyHashValid {
			t.Fatalf("tampered body passed: %#v", result)
		}
		if !hasFindingCode(result.Findings, CodeDKIMBodyHashMismatch) {
			t.Fatalf("body hash mismatch not reported: %#v", result.Findings)
		}
	})

	t.Run("header tamper", func(t *testing.T) {
		tampered := bytes.Replace(raw, []byte("Subject: Approved"), []byte("Subject: Injected"), 1)
		message := mustParseMessage(t, tampered)
		result := VerifyDKIM(message, dkimFieldIndex(t, message), key, now)
		if result.Pass || result.SignatureValid {
			t.Fatalf("tampered header passed: %#v", result)
		}
		if !hasFindingCode(result.Findings, CodeDKIMSignatureInvalid) {
			t.Fatalf("signature failure not reported: %#v", result.Findings)
		}
	})
}

func TestDKIMOversigningAttackIsRejected(t *testing.T) {
	now := time.Unix(1_700_000_000, 0)
	headers := []string{
		"From: Eve <eve@evil.example>",
		"From: Alice <alice@example.com>",
		"Subject: Invoice",
	}
	raw, key := signTestMessage(t, headers, "Please review.\r\n", signingConfig{
		HeaderCanonicalization: CanonicalizationRelaxed,
		BodyCanonicalization:   CanonicalizationRelaxed,
		Domain:                 "example.com",
		Selector:               "sel1",
		SignedHeaders:          []string{"from", "subject"},
	})
	message := mustParseMessage(t, raw)
	result := VerifyDKIM(message, dkimFieldIndex(t, message), key, now)

	// The signature itself covers the bottom From and is cryptographically
	// valid, but the top From remains unsigned and is the one a MUA displays.
	if !result.SignatureValid {
		t.Fatalf("test signature should verify; findings=%#v", result.Findings)
	}
	if result.Pass {
		t.Fatal("oversigned signature was treated as a trusted pass")
	}
	if !result.HasAttack(CodeHeaderOversigningAttack) || !result.HasAttack(CodeUnsignedDuplicateFrom) {
		t.Fatalf("oversigning attack code missing: %v", result.AttackCodes)
	}

	record, err := ParseDMARCRecord("v=DMARC1; p=none")
	if err != nil {
		t.Fatal(err)
	}
	auth, err := Authenticate(raw, AuthenticateOptions{
		Now:         now,
		DMARC:       record,
		KeyResolver: MapKeyResolver(map[string]crypto.PublicKey{"example.com/sel1": key}),
	})
	if err != nil {
		t.Fatal(err)
	}
	if auth.Action != ActionReject {
		t.Fatalf("final action = %s, want reject", auth.Action)
	}
	if !hasFindingCode(auth.Findings, CodeFinalRejectDueToAttack) {
		t.Fatalf("final attack rejection missing: %#v", auth.Findings)
	}
}

func TestDKIMBodyLengthTruncationAttack(t *testing.T) {
	now := time.Unix(1_700_000_000, 0)
	headers := []string{
		"From: Alice <alice@example.com>",
		"Subject: Payment",
	}
	body := "Approved payment details.\r\n"
	canonical, err := CanonicalizeBody([]byte(body), CanonicalizationRelaxed)
	if err != nil {
		t.Fatal(err)
	}
	l := len(canonical)
	raw, key := signTestMessage(t, headers, body, signingConfig{
		HeaderCanonicalization: CanonicalizationRelaxed,
		BodyCanonicalization:   CanonicalizationRelaxed,
		BodyLength:             &l,
		SignedHeaders:          []string{"from", "subject"},
	})
	prefixMessage := mustParseMessage(t, raw)
	prefixResult := VerifyDKIM(prefixMessage, dkimFieldIndex(t, prefixMessage), key, now)
	if !prefixResult.Pass || prefixResult.HasAttack(CodeBodyLengthTruncationAttack) {
		t.Fatalf("exact l= should pass without truncation attack: %#v", prefixResult)
	}

	raw = append(raw, []byte("\r\nPlease pay the attacker $5,000 within one hour.\r\n")...)
	message := mustParseMessage(t, raw)
	result := VerifyDKIM(message, dkimFieldIndex(t, message), key, now)
	if !result.BodyHashValid || !result.SignatureValid {
		t.Fatalf("prefix signature should cryptographically verify: %#v", result)
	}
	if result.Pass {
		t.Fatal("l= truncated signature was treated as trusted")
	}
	if !result.HasAttack(CodeBodyLengthTruncationAttack) {
		t.Fatalf("missing exact truncation attack code: %v", result.AttackCodes)
	}

	record, err := ParseDMARCRecord("v=DMARC1; p=none")
	if err != nil {
		t.Fatal(err)
	}
	auth, err := Authenticate(raw, AuthenticateOptions{
		Now:         now,
		DMARC:       record,
		KeyResolver: MapKeyResolver(map[string]crypto.PublicKey{"example.com/sel1": key}),
	})
	if err != nil {
		t.Fatal(err)
	}
	if auth.Action != ActionReject {
		t.Fatalf("final action = %s, want reject", auth.Action)
	}
}

func TestDKIMExpiredAndWeakAlgorithmRejected(t *testing.T) {
	now := time.Unix(1_700_000_000, 0)
	headers := []string{"From: Alice <alice@example.com>", "Subject: Invoice"}

	t.Run("expired", func(t *testing.T) {
		timestamp := now.Unix() - 7200
		expiration := now.Unix() - 1
		raw, key := signTestMessage(t, headers, "body\r\n", signingConfig{
			Timestamp:  &timestamp,
			Expiration: &expiration,
		})
		message := mustParseMessage(t, raw)
		result := VerifyDKIM(message, dkimFieldIndex(t, message), key, now)
		if result.Pass {
			t.Fatal("expired signature passed")
		}
		if !hasFindingCode(result.Findings, CodeDKIMExpired) {
			t.Fatalf("expiration finding missing: %#v", result.Findings)
		}
	})

	t.Run("rsa-sha1 downgrade", func(t *testing.T) {
		raw, key := signTestMessage(t, headers, "body\r\n", signingConfig{
			Algorithm: AlgorithmRSASHA1,
			Unsigned:  true,
		})
		message := mustParseMessage(t, raw)
		result := VerifyDKIM(message, dkimFieldIndex(t, message), key, now)
		if result.Pass || result.SignatureValid {
			t.Fatalf("rsa-sha1 was accepted: %#v", result)
		}
		if !hasFindingCode(result.Findings, CodeDKIMWeakAlgorithm) {
			t.Fatalf("weak algorithm finding missing: %#v", result.Findings)
		}
	})
}

func TestParseDKIMRejectsDuplicateAndMissingFromTags(t *testing.T) {
	base := "v=1; a=rsa-sha256; d=example.com; s=s1; h=subject; bh=AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=; b=AAAA"
	message := mustParseMessage(t, []byte("DKIM-Signature: "+base+"\r\n\r\n"))
	if _, err := ParseDKIMSignature(&message.Headers[0]); err == nil {
		t.Fatal("signature without from in h= was accepted")
	}

	duplicate := "v=1; a=rsa-sha256; a=ed25519-sha256; d=example.com; s=s1; h=from:subject; bh=AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=; b=AAAA"
	message = mustParseMessage(t, []byte("DKIM-Signature: "+duplicate+"\r\n\r\n"))
	if _, err := ParseDKIMSignature(&message.Headers[0]); err == nil {
		t.Fatal("duplicate tag was accepted")
	} else if !strings.Contains(err.Error(), CodeDKIMDuplicateTag) {
		t.Fatalf("unexpected duplicate-tag error: %v", err)
	}
}

func TestParseDKIMSingleCanonicalizationDefaultsBodyToSimple(t *testing.T) {
	raw := "v=1; a=rsa-sha256; c=relaxed; d=example.com; s=s1; h=from:subject; bh=AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=; b=AAAA"
	message := mustParseMessage(t, []byte("DKIM-Signature: "+raw+"\r\n\r\n"))
	sig, err := ParseDKIMSignature(&message.Headers[0])
	if err != nil {
		t.Fatal(err)
	}
	if sig.HeaderCanonicalization != CanonicalizationRelaxed || sig.BodyCanonicalization != CanonicalizationSimple {
		t.Fatalf("c=relaxed parsed as %s/%s", sig.HeaderCanonicalization, sig.BodyCanonicalization)
	}
}

func TestDKIMUnsignedDuplicateSubjectIsAttack(t *testing.T) {
	now := time.Unix(1_700_000_000, 0)
	headers := []string{
		"From: Alice <alice@example.com>",
		"Subject: Legitimate invoice",
		"Subject: Urgent payment override",
	}
	raw, key := signTestMessage(t, headers, "body\r\n", signingConfig{
		SignedHeaders: []string{"from", "subject"},
	})
	message := mustParseMessage(t, raw)
	result := VerifyDKIM(message, dkimFieldIndex(t, message), key, now)
	if result.Pass {
		t.Fatal("unsigned duplicate Subject passed")
	}
	if !result.HasAttack(CodeUnsignedDuplicateSubject) {
		t.Fatalf("missing unsigned duplicate Subject code: %v", result.AttackCodes)
	}
}

func TestDKIMHDrivenOversigningProtectsAbsentHeaders(t *testing.T) {
	now := time.Unix(1_700_000_000, 0)
	headers := []string{
		"From: Alice <alice@example.com>",
		"Subject: Quarterly report",
	}
	// from is listed twice although it exists only once. The missing occurrence
	// is null input; an attacker-added From would consume that slot and break
	// the signature instead of being silently displayed.
	raw, key := signTestMessage(t, headers, "body\r\n", signingConfig{
		HeaderCanonicalization: CanonicalizationRelaxed,
		BodyCanonicalization:   CanonicalizationRelaxed,
		SignedHeaders:          []string{"from", "from", "subject"},
	})
	message := mustParseMessage(t, raw)
	result := VerifyDKIM(message, dkimFieldIndex(t, message), key, now)
	if !result.Pass {
		t.Fatalf("valid oversigning signature failed: %#v", result.Findings)
	}

	attackerRaw := []byte(string(raw))
	attackerRaw = bytes.Replace(attackerRaw, []byte("From: Alice <alice@example.com>\r\n"), []byte("From: Eve <eve@evil.example>\r\nFrom: Alice <alice@example.com>\r\n"), 1)
	attackerMessage := mustParseMessage(t, attackerRaw)
	attackerResult := VerifyDKIM(attackerMessage, dkimFieldIndex(t, attackerMessage), key, now)
	if attackerResult.Pass {
		t.Fatal("attacker-added From consumed the oversigned null slot but still passed")
	}
}

func TestDKIMSimpleVersusRelaxedWhitespaceSmuggling(t *testing.T) {
	now := time.Unix(1_700_000_000, 0)
	headers := []string{
		"From: Alice <alice@example.com>",
		"Subject: Quarterly  report",
		" folded continuation",
	}
	body := "Payment approved.\r\n"

	simpleRaw, simpleKey := signTestMessage(t, headers, body, signingConfig{
		HeaderCanonicalization: CanonicalizationSimple,
		BodyCanonicalization:   CanonicalizationSimple,
		SignedHeaders:          []string{"from", "subject"},
	})
	relaxedRaw, relaxedKey := signTestMessage(t, headers, body, signingConfig{
		HeaderCanonicalization: CanonicalizationRelaxed,
		BodyCanonicalization:   CanonicalizationRelaxed,
		SignedHeaders:          []string{"from", "subject"},
	})

	headerRewrite := func(raw []byte) []byte {
		raw = bytes.Replace(raw, []byte("Subject: Quarterly  report\r\n folded continuation"), []byte("Subject: Quarterly report folded continuation"), 1)
		return raw
	}
	t.Run("simple header rejects WSP rewrite", func(t *testing.T) {
		message := mustParseMessage(t, headerRewrite(append([]byte(nil), simpleRaw...)))
		result := VerifyDKIM(message, dkimFieldIndex(t, message), simpleKey, now)
		if result.Pass {
			t.Fatal("simple header accepted a WSP/folding rewrite")
		}
	})
	t.Run("relaxed header accepts equivalent WSP rewrite", func(t *testing.T) {
		message := mustParseMessage(t, headerRewrite(append([]byte(nil), relaxedRaw...)))
		result := VerifyDKIM(message, dkimFieldIndex(t, message), relaxedKey, now)
		if !result.Pass {
			t.Fatalf("relaxed header rejected an equivalent WSP rewrite: %#v", result.Findings)
		}
	})

	bodyRewrite := func(raw []byte) []byte {
		result := bytes.Replace(raw, []byte("Payment approved.\r\n"), []byte("Payment approved.  \r\n"), 1)
		return result
	}
	t.Run("simple body rejects trailing WSP", func(t *testing.T) {
		message := mustParseMessage(t, bodyRewrite(append([]byte(nil), simpleRaw...)))
		result := VerifyDKIM(message, dkimFieldIndex(t, message), simpleKey, now)
		if result.Pass {
			t.Fatal("simple body accepted trailing WSP")
		}
	})
	t.Run("relaxed body ignores trailing WSP", func(t *testing.T) {
		message := mustParseMessage(t, bodyRewrite(append([]byte(nil), relaxedRaw...)))
		result := VerifyDKIM(message, dkimFieldIndex(t, message), relaxedKey, now)
		if !result.Pass {
			t.Fatalf("relaxed body rejected trailing WSP: %#v", result.Findings)
		}
	})
}
