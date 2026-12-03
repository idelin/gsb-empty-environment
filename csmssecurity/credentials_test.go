package csmssecurity

import (
	"encoding/base64"
	"encoding/hex"
	"errors"
	"testing"
)

func TestPBKDF2SHA256KnownVectors(t *testing.T) {
	t.Parallel()
	tests := []struct {
		iterations int
		want       string
	}{
		{1, "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b"},
		{2, "ae4d0c95af6b46d32d0adff928f06dd02a303f8ef3c251dfd6e2d85a95474c43"},
	}
	for _, test := range tests {
		got := pbkdf2SHA256([]byte("password"), []byte("salt"), test.iterations, 32)
		if hex.EncodeToString(got) != test.want {
			t.Fatalf("PBKDF2(%d) = %x, want %s", test.iterations, got, test.want)
		}
	}
}

func TestCredentialRecordRoundTripAndIdentityBinding(t *testing.T) {
	record, err := newCredentialRecord("CP-001", "ocpp", "correct horse battery staple", MinPBKDF2Iterations)
	if err != nil {
		t.Fatalf("new credential: %v", err)
	}
	if !record.VerifyPassword("correct horse battery staple") {
		t.Fatal("valid password was rejected")
	}
	if record.VerifyPassword("wrong password") {
		t.Fatal("wrong password was accepted")
	}

	transplanted := record
	transplanted.StationID = "CP-002"
	if transplanted.VerifyPassword("correct horse battery staple") {
		t.Fatal("credential was accepted after station identity substitution")
	}

	record.Digest = append([]byte(nil), record.Digest...)
	record.Digest[0] ^= 0xff
	if record.VerifyPassword("correct horse battery staple") {
		t.Fatal("tampered digest was accepted")
	}
}

func TestCredentialStoreAddReplaceAndAuthentication(t *testing.T) {
	store := NewCredentialStore()
	record, err := newCredentialRecord("CP-001", "operator", "secret-one", MinPBKDF2Iterations)
	if err != nil {
		t.Fatal(err)
	}
	if err := store.Add(record); err != nil {
		t.Fatal(err)
	}
	if !store.Authenticate("CP-001", "operator", "secret-one") {
		t.Fatal("valid stored credential was rejected")
	}
	if store.Authenticate("CP-001", "operator", "secret-two") {
		t.Fatal("wrong stored credential was accepted")
	}
	if store.Authenticate("CP-002", "operator", "secret-one") {
		t.Fatal("credential was accepted for a different station")
	}
	if store.Authenticate("CP-001", "missing", "secret-one") {
		t.Fatal("missing account was accepted")
	}
	if err := store.Add(record); !errors.Is(err, ErrDuplicateCredential) {
		t.Fatalf("duplicate Add error = %v, want ErrDuplicateCredential", err)
	}

	replacement, err := newCredentialRecord("CP-001", "operator", "secret-two", MinPBKDF2Iterations)
	if err != nil {
		t.Fatal(err)
	}
	if err := store.Replace(replacement); err != nil {
		t.Fatal(err)
	}
	if store.Authenticate("CP-001", "operator", "secret-one") {
		t.Fatal("old password survived deliberate replacement")
	}
	if !store.Authenticate("CP-001", "operator", "secret-two") {
		t.Fatal("replacement password was rejected")
	}
}

func TestCredentialRecordRejectsWeakOrMalformedStorage(t *testing.T) {
	tests := []struct {
		name   string
		mutate func(*CredentialRecord)
	}{
		{"short salt", func(record *CredentialRecord) { record.Salt = record.Salt[:8] }},
		{"short digest", func(record *CredentialRecord) { record.Digest = record.Digest[:16] }},
		{"zero iterations", func(record *CredentialRecord) { record.Iterations = 0 }},
		{"excessive iterations", func(record *CredentialRecord) { record.Iterations = MaxPBKDF2Iterations + 1 }},
		{"empty station", func(record *CredentialRecord) { record.StationID = "" }},
		{"colon username", func(record *CredentialRecord) { record.Username = "a:b" }},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			record, err := newCredentialRecord("CP-001", "user", "password", MinPBKDF2Iterations)
			if err != nil {
				t.Fatal(err)
			}
			test.mutate(&record)
			if err := record.Validate(); !errors.Is(err, ErrInvalidCredential) {
				t.Fatalf("Validate error = %v, want ErrInvalidCredential", err)
			}
			if record.VerifyPassword("password") {
				t.Fatal("malformed record was accepted")
			}
		})
	}
}

func TestParseBasicAuthorization(t *testing.T) {
	header := "Basic " + base64.StdEncoding.EncodeToString([]byte("user:password:with:colons"))
	username, password, err := ParseBasicAuthorization(header)
	if err != nil {
		t.Fatal(err)
	}
	if username != "user" || password != "password:with:colons" {
		t.Fatalf("parsed username=%q password=%q", username, password)
	}

	for _, malformed := range []string{
		"",
		"Bearer token",
		"Basic",
		"Basic ",
		"Basic !!!",
		"Basic " + base64.StdEncoding.EncodeToString([]byte(":password")),
		"Basic " + base64.StdEncoding.EncodeToString([]byte("user:")),
		"Basic " + base64.StdEncoding.EncodeToString([]byte("a:b\nc:password")),
	} {
		if _, _, err := ParseBasicAuthorization(malformed); !errors.Is(err, ErrAuthentication) {
			t.Fatalf("ParseBasicAuthorization(%q) error = %v, want ErrAuthentication", malformed, err)
		}
	}
}
