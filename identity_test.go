package stirshaken_test

import (
	"encoding/base64"
	"encoding/json"
	"errors"
	"strings"
	"testing"

	ss "formal.local/w06-72f8f163b9"
)

func b64u(t *testing.T, b []byte) string {
	t.Helper()
	return base64.RawURLEncoding.EncodeToString(b)
}

func b64uJSON(t *testing.T, v any) string {
	t.Helper()
	b, err := json.Marshal(v)
	if err != nil {
		t.Fatalf("marshal json: %v", err)
	}
	return b64u(t, b)
}

func sampleHeaderJSON(x5u, alg, typ, ppt string) map[string]any {
	return map[string]any{"alg": alg, "typ": typ, "ppt": ppt, "x5u": x5u}
}

func TestParseIdentityHeaderFull(t *testing.T) {
	h := b64uJSON(t, sampleHeaderJSON(testX5U, "ES256", "passport", "shaken"))
	p := b64u(t, []byte(`{"attest":"A"}`))
	s := b64u(t, make([]byte, 64))
	value := "Identity: " + h + "." + p + "." + s +
		";info=<" + testX5U + ">;alg=ES256;ppt=shaken"

	id, err := ss.ParseIdentityHeaderField(value)
	if err != nil {
		t.Fatalf("ParseIdentityHeaderField: %v", err)
	}
	if id.Compact || id.FullyCompact {
		t.Fatal("full form must not be compact")
	}
	if id.Header.Alg != "ES256" || id.Header.Typ != "passport" || id.Header.Ppt != "shaken" || id.Header.X5U != testX5U {
		t.Fatalf("header wrong: %+v", id.Header)
	}
	if id.InfoURI != testX5U || id.AlgParam != "ES256" || id.PptParam != "shaken" {
		t.Fatalf("params wrong: info=%q alg=%q ppt=%q", id.InfoURI, id.AlgParam, id.PptParam)
	}
	if string(id.Payload) != `{"attest":"A"}` {
		t.Fatalf("payload decoded wrong: %s", id.Payload)
	}
	if len(id.Signature) != 64 {
		t.Fatalf("signature len = %d", len(id.Signature))
	}
	if err := id.CheckInfoDomain([]string{testHost}); err != nil {
		t.Fatalf("domain check: %v", err)
	}
}

func TestParseIdentityCompactShape(t *testing.T) {
	h := b64uJSON(t, sampleHeaderJSON(testX5U, "ES256", "passport", "shaken"))
	s := b64u(t, make([]byte, 64))
	value := h + ".." + s + ";info=" + testX5U + ";alg=ES256;ppt=shaken" // bare info URI, no brackets
	id, err := ss.ParseIdentityHeader(value)
	if err != nil {
		t.Fatalf("ParseIdentityHeader compact: %v", err)
	}
	if !id.Compact || id.FullyCompact {
		t.Fatalf("expected task compact h..s, got compact=%v fully=%v", id.Compact, id.FullyCompact)
	}
	if id.Payload != nil {
		t.Fatal("compact form must not decode a payload segment")
	}
	if id.InfoURI != testX5U {
		t.Fatalf("bare info URI not parsed: %q", id.InfoURI)
	}

	// Fully compact "..sig".
	full := ".." + s + ";info=<" + testX5U + ">;alg=ES256;ppt=shaken"
	id2, err := ss.ParseIdentityHeader(full)
	if err != nil {
		t.Fatalf("ParseIdentityHeader fully compact: %v", err)
	}
	if !id2.FullyCompact || !id2.Compact || id2.Header != nil {
		t.Fatalf("expected fully compact, got %+v", id2)
	}
}

func TestParseIdentityRejects(t *testing.T) {
	goodH := b64uJSON(t, sampleHeaderJSON(testX5U, "ES256", "passport", "shaken"))
	p := b64u(t, []byte(`{}`))
	s := b64u(t, make([]byte, 64))
	token := goodH + "." + p + "." + s

	cases := map[string]string{
		"empty":                "",
		"no params":            token,
		"missing info":         token + ";alg=ES256;ppt=shaken",
		"missing alg":          token + ";info=<" + testX5U + ">;ppt=shaken",
		"missing ppt":          token + ";info=<" + testX5U + ">;alg=ES256",
		"info http":            token + ";info=http://" + testHost + "/leaf.pem;alg=ES256;ppt=shaken",
		"info bad url":         token + ";info=<not a uri>;alg=ES256;ppt=shaken",
		"param alg none":       token + ";info=<" + testX5U + ">;alg=none;ppt=shaken",
		"param ppt wrong":      token + ";info=<" + testX5U + ">;alg=ES256;ppt=other",
		"duplicate param":      token + ";info=<" + testX5U + ">;info=<" + testX5U + ">;alg=ES256;ppt=shaken",
		"wrong segment count":  goodH + "." + p + ";info=<" + testX5U + ">;alg=ES256;ppt=shaken",
		"empty signature":      goodH + "." + p + ".;info=<" + testX5U + ">;alg=ES256;ppt=shaken",
		"x5u info mismatch":    withHeader(t, map[string]any{"alg": "ES256", "typ": "passport", "ppt": "shaken", "x5u": "https://other.example.com/c.pem"}, p, s) + ";info=<" + testX5U + ">;alg=ES256;ppt=shaken",
		"header alg none":      withHeader(t, map[string]any{"alg": "none", "typ": "passport", "ppt": "shaken", "x5u": testX5U}, p, s) + ";info=<" + testX5U + ">;alg=ES256;ppt=shaken",
		"header alg HS256":     withHeader(t, map[string]any{"alg": "HS256", "typ": "passport", "ppt": "shaken", "x5u": testX5U}, p, s) + ";info=<" + testX5U + ">;alg=ES256;ppt=shaken",
		"header typ wrong":     withHeader(t, map[string]any{"alg": "ES256", "typ": "JWT", "ppt": "shaken", "x5u": testX5U}, p, s) + ";info=<" + testX5U + ">;alg=ES256;ppt=shaken",
		"header ppt wrong":     withHeader(t, map[string]any{"alg": "ES256", "typ": "passport", "ppt": "notshaken", "x5u": testX5U}, p, s) + ";info=<" + testX5U + ">;alg=ES256;ppt=shaken",
		"alg param mismatch":   withHeader(t, sampleHeaderJSON(testX5U, "ES256", "passport", "shaken"), p, s) + ";info=<" + testX5U + ">;alg=RS256;ppt=shaken",
		"duplicate header key": dupHeaderToken(t, p, s),
	}
	for name, value := range cases {
		t.Run(name, func(t *testing.T) {
			_, err := ss.ParseIdentityHeader(value)
			if err == nil {
				t.Fatalf("ParseIdentityHeader(%s) expected error", name)
			}
		})
	}
}

func withHeader(t *testing.T, h map[string]any, p, s string) string {
	return b64uJSON(t, h) + "." + p + "." + s
}

func dupHeaderToken(t *testing.T, p, s string) string {
	// Raw header JSON with a duplicated alg member.
	raw := []byte(`{"alg":"ES256","alg":"none","typ":"passport","ppt":"shaken","x5u":"` + testX5U + `"}`)
	return b64u(t, raw) + "." + p + "." + s + ";info=<" + testX5U + ">;alg=ES256;ppt=shaken"
}

func TestCheckInfoDomainAllowlist(t *testing.T) {
	h := b64uJSON(t, sampleHeaderJSON(testX5U, "ES256", "passport", "shaken"))
	s := b64u(t, make([]byte, 64))
	id, err := ss.ParseIdentityHeader(h + ".." + s + ";info=<" + testX5U + ">;alg=ES256;ppt=shaken")
	if err != nil {
		t.Fatal(err)
	}
	if err := id.CheckInfoDomain([]string{"stir.example.net"}); err != nil {
		t.Fatalf("exact host should be allowed: %v", err)
	}

	id2 := mustParseInfo(t, "https://cert.stir.example.net/leaf.pem")
	if err := id2.CheckInfoDomain([]string{"stir.example.net"}); err != nil {
		t.Fatalf("sub-domain of zone entry should be allowed: %v", err)
	}
	id3 := mustParseInfo(t, "https://cert.stir.example.net/leaf.pem")
	if err := id3.CheckInfoDomain([]string{"*.stir.example.net"}); err != nil {
		t.Fatalf("wildcard should match: %v", err)
	}
	id4 := mustParseInfo(t, "https://evil.example.org/leaf.pem")
	err = id4.CheckInfoDomain([]string{"stir.example.net", "*.trusted.test"})
	if !errors.Is(err, ss.ErrInfoDomainUntrusted) {
		t.Fatalf("expected ErrInfoDomainUntrusted, got %v", err)
	}

	// Port is stripped for host matching.
	id5 := mustParseInfo(t, "https://stir.example.net:8443/leaf.pem")
	if err := id5.CheckInfoDomain([]string{"stir.example.net"}); err != nil {
		t.Fatalf("host with port should match: %v", err)
	}
}

func mustParseInfo(t *testing.T, info string) *ss.Identity {
	t.Helper()
	h := b64uJSON(t, sampleHeaderJSON(info, "ES256", "passport", "shaken"))
	s := b64u(t, make([]byte, 64))
	id, err := ss.ParseIdentityHeader(h + "." + b64u(t, []byte(`{}`)) + "." + s +
		";info=<" + info + ">;alg=ES256;ppt=shaken")
	if err != nil {
		t.Fatalf("parse info %s: %v", info, err)
	}
	return id
}

func TestIdentityHeaderPrefixTolerance(t *testing.T) {
	h := b64uJSON(t, sampleHeaderJSON(testX5U, "ES256", "passport", "shaken"))
	s := b64u(t, make([]byte, 64))
	line := strings.ToLower(ss.IdentityHeader) + ": " + h + "." + b64u(t, []byte(`{}`)) + "." + s +
		";info=<" + testX5U + ">;alg=ES256;ppt=shaken"
	if _, err := ss.ParseIdentityHeaderField(line); err != nil {
		t.Fatalf("prefixed header line should parse: %v", err)
	}
}

func TestParseIdentityHeaderFoldedLine(t *testing.T) {
	h := b64uJSON(t, sampleHeaderJSON(testX5U, "ES256", "passport", "shaken"))
	p := b64u(t, []byte(`{}`))
	s := b64u(t, make([]byte, 64))
	// Simulate a folded long JWS line (CRLF + tab continuation).
	folded := h[:len(h)/2] + "\r\n\t" + h[len(h)/2:] + "." + p + "." + s +
		";info=<" + testX5U + ">;alg=ES256;ppt=shaken"
	id, err := ss.ParseIdentityHeaderField("Identity: " + folded)
	if err != nil {
		t.Fatalf("folded header should parse after unfolding: %v", err)
	}
	if id.HeaderB64 != h {
		t.Fatal("folded header segment must unfold to the original base64url")
	}
}
