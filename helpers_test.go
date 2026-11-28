package mailauth

import (
	"crypto"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"encoding/base64"
	"fmt"
	"strings"
	"testing"
)

type signingConfig struct {
	Algorithm              string
	HeaderCanonicalization Canonicalization
	BodyCanonicalization   Canonicalization
	Domain                 string
	Selector               string
	SignedHeaders          []string
	Timestamp              *int64
	Expiration             *int64
	BodyLength             *int
	Unsigned               bool
}

func signTestMessage(t *testing.T, headerLines []string, body string, cfg signingConfig) ([]byte, crypto.PublicKey) {
	t.Helper()
	if cfg.Algorithm == "" {
		cfg.Algorithm = AlgorithmRSASHA256
	}
	if cfg.Domain == "" {
		cfg.Domain = "example.com"
	}
	if cfg.Selector == "" {
		cfg.Selector = "sel1"
	}
	if len(cfg.SignedHeaders) == 0 {
		cfg.SignedHeaders = []string{"from", "subject"}
	}
	if cfg.HeaderCanonicalization == "" {
		cfg.HeaderCanonicalization = CanonicalizationSimple
	}
	if cfg.BodyCanonicalization == "" {
		cfg.BodyCanonicalization = CanonicalizationSimple
	}

	var privateKey crypto.Signer
	var publicKey crypto.PublicKey
	switch cfg.Algorithm {
	case AlgorithmEd25519SHA256:
		pub, priv, err := ed25519.GenerateKey(rand.Reader)
		if err != nil {
			t.Fatalf("generate Ed25519 key: %v", err)
		}
		privateKey, publicKey = priv, pub
	default:
		key, err := rsa.GenerateKey(rand.Reader, 2048)
		if err != nil {
			t.Fatalf("generate RSA key: %v", err)
		}
		privateKey, publicKey = key, &key.PublicKey
	}

	canonicalBody, err := CanonicalizeBody([]byte(body), cfg.BodyCanonicalization)
	if err != nil {
		t.Fatalf("canonicalize body: %v", err)
	}
	hashBody := canonicalBody
	if cfg.BodyLength != nil {
		l := *cfg.BodyLength
		if l < 0 || l > len(canonicalBody) {
			t.Fatalf("invalid test body length %d for %d-byte body", l, len(canonicalBody))
		}
		hashBody = canonicalBody[:l]
	}
	bodyDigest := sha256.Sum256(hashBody)
	tags := []string{
		"v=1",
		"a=" + cfg.Algorithm,
		"c=" + string(cfg.HeaderCanonicalization) + "/" + string(cfg.BodyCanonicalization),
		"d=" + cfg.Domain,
		"s=" + cfg.Selector,
		"h=" + strings.Join(cfg.SignedHeaders, ":"),
		"bh=" + base64.StdEncoding.EncodeToString(bodyDigest[:]),
	}
	if cfg.Timestamp != nil {
		tags = append(tags, fmt.Sprintf("t=%d", *cfg.Timestamp))
	}
	if cfg.Expiration != nil {
		tags = append(tags, fmt.Sprintf("x=%d", *cfg.Expiration))
	}
	if cfg.BodyLength != nil {
		tags = append(tags, fmt.Sprintf("l=%d", *cfg.BodyLength))
	}
	// A folded b= tag exercises RFC 5322 unfolding and RFC 6376 b= blanking.
	placeholderHeader := "DKIM-Signature: " + strings.Join(tags, "; ") + ";\r\n b=AAAA"
	placeholderRaw := composeRawMessage(headerLines, placeholderHeader, body)
	placeholderMessage, err := ParseMessage(placeholderRaw)
	if err != nil {
		t.Fatalf("parse placeholder message: %v", err)
	}
	sigField := placeholderMessage.FirstHeader("dkim-signature")
	if sigField == nil {
		t.Fatal("placeholder DKIM-Signature not found")
	}
	sig, err := ParseDKIMSignature(sigField)
	if err != nil {
		t.Fatalf("parse placeholder signature: %v", err)
	}
	input, _, err := buildDKIMSignatureInput(placeholderMessage, sigField, sig)
	if err != nil {
		t.Fatalf("build signature input: %v", err)
	}
	digest := sha256.Sum256(input)

	signature := []byte("AAAA")
	if !cfg.Unsigned {
		switch cfg.Algorithm {
		case AlgorithmRSASHA256:
			rsaKey, ok := privateKey.(*rsa.PrivateKey)
			if !ok {
				t.Fatal("RSA private key missing")
			}
			signature, err = rsa.SignPKCS1v15(rand.Reader, rsaKey, crypto.SHA256, digest[:])
			if err != nil {
				t.Fatalf("RSA sign: %v", err)
			}
		case AlgorithmEd25519SHA256:
			edKey, ok := privateKey.(ed25519.PrivateKey)
			if !ok {
				t.Fatal("Ed25519 private key missing")
			}
			signature = ed25519.Sign(edKey, digest[:])
		}
	}

	finalHeader := strings.Replace(placeholderHeader, "b=AAAA", "b="+base64.StdEncoding.EncodeToString(signature), 1)
	return composeRawMessage(headerLines, finalHeader, body), publicKey
}

func composeRawMessage(headerLines []string, signatureHeader, body string) []byte {
	var out strings.Builder
	for _, line := range headerLines {
		out.WriteString(line)
		out.WriteString("\r\n")
	}
	out.WriteString(signatureHeader)
	out.WriteString("\r\n")
	out.WriteString("\r\n")
	out.WriteString(body)
	return []byte(out.String())
}

func mustParseMessage(t *testing.T, raw []byte) *Message {
	t.Helper()
	message, err := ParseMessage(raw)
	if err != nil {
		t.Fatalf("parse message: %v", err)
	}
	return message
}

func dkimFieldIndex(t *testing.T, message *Message) int {
	t.Helper()
	field := message.FirstHeader("dkim-signature")
	if field == nil {
		t.Fatal("DKIM-Signature not found")
	}
	return field.Index
}

func hasFindingCode(findings []Finding, code string) bool {
	for _, f := range findings {
		if f.Code == code {
			return true
		}
	}
	return false
}
