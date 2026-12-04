package sts_test

import (
	"context"
	"strings"
	"testing"
	"time"

	"formal.local/w05-9ecee17348/sts"
)

func TestVerifyAcrossAlgorithms(t *testing.T) {
	f := newFixture(t, 4)
	expiry := f.now.Add(time.Hour)

	for _, name := range []string{"rsa", "ec", "hmac"} {
		t.Run(name, func(t *testing.T) {
			raw := token(t, f.signers[name], baseClaims("user-1", expiry))
			verified, err := sts.Verify(context.Background(), raw, f.resolver, sts.VerifyOptions{
				ExpectedAudience: []string{audAPI},
				Now:              func() time.Time { return f.now },
			})
			if err != nil {
				t.Fatalf("verify %s: %v", name, err)
			}
			if verified.Claims.Subject != "user-1" || verified.Header.KeyID == "" {
				t.Fatalf("unexpected verified token: %+v", verified)
			}
		})
	}
}

func TestVerifyRejectsNoneAlg(t *testing.T) {
	f := newFixture(t, 4)
	raw := token(t, f.signers["rsa"], baseClaims("user-1", f.now.Add(time.Hour)))

	parts := strings.Split(raw, ".")
	forged := parts[0]
	// Rebuild the header with alg=none and an empty signature.
	headerJSON := `{"alg":"none","typ":"JWT"}`
	forged = encodeSegment(headerJSON) + "." + parts[1] + "."

	_, err := sts.Verify(context.Background(), forged, f.resolver, sts.VerifyOptions{
		Now: func() time.Time { return f.now },
	})
	expectErrorCode(t, err, sts.ErrInvalidToken)
}

func TestVerifyRejectsTamperedSignatureAndWrongKey(t *testing.T) {
	f := newFixture(t, 4)
	raw := token(t, f.signers["hmac"], baseClaims("user-1", f.now.Add(time.Hour)))

	tampered := raw[:len(raw)-2]
	if strings.HasSuffix(tampered, "A") {
		tampered += "B"
	} else {
		tampered += "A"
	}
	_, err := sts.Verify(context.Background(), tampered, f.resolver, sts.VerifyOptions{
		Now: func() time.Time { return f.now },
	})
	expectErrorCode(t, err, sts.ErrInvalidToken)

	// A token signed with a different HMAC key must fail verification.
	otherSigner := sts.HMACSigner{
		Secret: mustSecret(32),
		Alg:    "HS256",
		Kid:    "other-hmac",
	}
	foreign := token(t, otherSigner, baseClaims("user-1", f.now.Add(time.Hour)))
	_, err = sts.Verify(context.Background(), foreign, f.resolver, sts.VerifyOptions{
		Now: func() time.Time { return f.now },
	})
	expectErrorCode(t, err, sts.ErrInvalidToken)
}

func TestVerifyRejectsMalformedTokens(t *testing.T) {
	f := newFixture(t, 4)
	opts := sts.VerifyOptions{Now: func() time.Time { return f.now }}

	for _, raw := range []string{"", "a.b", "a.b.c.d", "###.###.###"} {
		if _, err := sts.Verify(context.Background(), raw, f.resolver, opts); err == nil {
			t.Fatalf("malformed token %q accepted", raw)
		}
	}
}

func TestNumericDateAndAudienceJSON(t *testing.T) {
	f := newFixture(t, 4)
	claims := baseClaims("user-1", f.now.Add(time.Hour))
	raw := token(t, f.signers["ec"], claims)
	_, decoded := decodeRawParts(t, raw)
	if !decoded.Expiry.Valid || decoded.Expiry.Time.Unix() != claims.Expiry.Time.Unix() {
		t.Fatalf("numeric date round trip failed: %+v", decoded.Expiry)
	}

	claims.Audience = sts.Audience{audAPI, audBilling}
	raw = token(t, f.signers["ec"], claims)
	_, decoded = decodeRawParts(t, raw)
	if len(decoded.Audience) != 2 {
		t.Fatalf("audience round trip failed: %v", decoded.Audience)
	}
}
