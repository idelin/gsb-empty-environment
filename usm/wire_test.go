package usm

import (
	"bytes"
	"testing"
)

func testScopedGet(t *testing.T, requestID int) []byte {
	t.Helper()
	pdu, err := EncodeGetRequest(requestID, OIDSnmpEngineID)
	if err != nil {
		t.Fatalf("encode GetRequest: %v", err)
	}
	return EncodeScopedPDU([]byte{0x80, 0x00, 0x01}, []byte("context"), pdu)
}

func TestSecurityParametersAndMessageRoundTrip(t *testing.T) {
	original := SecurityParameters{
		AuthoritativeEngineID:    []byte{0x80, 0x00, 0x1f, 0x88, 0x01, 0x02},
		AuthoritativeEngineBoots: MaxEngineBoots,
		AuthoritativeEngineTime:  2147483000,
		UserName:                 "ops-admin",
		AuthenticationParameters: bytes.Repeat([]byte{0x11}, AuthDigestSize),
		PrivacyParameters:        []byte{1, 2, 3, 4, 5, 6, 7, 8},
	}
	wire, err := original.EncodeWire()
	if err != nil {
		t.Fatalf("encode security parameters: %v", err)
	}
	decoded, err := ParseSecurityParametersWire(wire)
	if err != nil {
		t.Fatalf("parse security parameters: %v", err)
	}
	if !bytes.Equal(decoded.AuthoritativeEngineID, original.AuthoritativeEngineID) ||
		decoded.AuthoritativeEngineBoots != original.AuthoritativeEngineBoots ||
		decoded.AuthoritativeEngineTime != original.AuthoritativeEngineTime ||
		decoded.UserName != original.UserName ||
		!bytes.Equal(decoded.AuthenticationParameters, original.AuthenticationParameters) ||
		!bytes.Equal(decoded.PrivacyParameters, original.PrivacyParameters) {
		t.Fatalf("round-trip mismatch:\n%+v\n%+v", decoded, original)
	}

	message := &Message{
		MessageID:      9001,
		MaxSize:        65507,
		Flags:          Flags(LevelAuthPriv, true),
		SecurityModel:  USMSecurityModel,
		Security:       original,
		PlainScopedPDU: testScopedGet(t, 9001),
	}
	message.Security.AuthenticationParameters = bytes.Repeat([]byte{0x22}, AuthDigestSize)
	message.Encrypted = true
	message.EncryptedPDU = []byte("encrypted-scoped-pdu-bytes")
	encoded, err := message.Marshal()
	if err != nil {
		t.Fatalf("marshal message: %v", err)
	}
	parsed, err := ParseMessage(encoded)
	if err != nil {
		t.Fatalf("parse message: %v", err)
	}
	if parsed.MessageID != 9001 || parsed.Flags != Flags(LevelAuthPriv, true) || !parsed.Encrypted {
		t.Fatalf("message header round-trip mismatch: %+v", parsed)
	}
	if !bytes.Equal(parsed.EncryptedPDU, message.EncryptedPDU) {
		t.Fatal("encrypted PDU round-trip mismatch")
	}
	if parsed.Security.AuthoritativeEngineBoots != MaxEngineBoots ||
		parsed.Security.AuthoritativeEngineTime != 2147483000 {
		t.Fatalf("timing round-trip mismatch: %+v", parsed.Security)
	}
}

func TestAuthenticationZeroFillBackfillAndVerify(t *testing.T) {
	authKey := bytes.Repeat([]byte("u"), 32)
	message := &Message{
		MessageID:     42,
		MaxSize:       65507,
		Flags:         Flags(LevelAuthNoPriv, true),
		SecurityModel: USMSecurityModel,
		Security: SecurityParameters{
			AuthoritativeEngineID:    []byte("engine-id"),
			AuthoritativeEngineBoots: 3,
			AuthoritativeEngineTime:  1000,
			UserName:                 "ops",
			AuthenticationParameters: make([]byte, AuthDigestSize),
		},
		PlainScopedPDU: testScopedGet(t, 42),
	}

	zeroWire, err := message.Marshal()
	if err != nil {
		t.Fatalf("marshal zero-auth message: %v", err)
	}
	offset, length, err := AuthenticationValueOffset(zeroWire)
	if err != nil {
		t.Fatalf("locate auth field: %v", err)
	}
	if length != AuthDigestSize {
		t.Fatalf("auth length = %d, want %d", length, AuthDigestSize)
	}
	for i := offset; i < offset+length; i++ {
		if zeroWire[i] != 0 {
			t.Fatalf("placeholder auth byte at %d is not zero", i)
		}
	}

	wantDigest := HMACSHA256(authKey, zeroWire)
	signed, err := AuthenticateWire(zeroWire, authKey)
	if err != nil {
		t.Fatalf("authenticate wire: %v", err)
	}
	if got := signed[offset : offset+length]; !bytes.Equal(got, wantDigest) {
		t.Fatal("backfilled digest does not equal HMAC over zero-filled message")
	}
	for i := 0; i < len(zeroWire); i++ {
		if i >= offset && i < offset+length {
			continue
		}
		if signed[i] != zeroWire[i] {
			t.Fatalf("signing changed non-authentication byte at %d", i)
		}
	}

	if err := VerifyWire(signed, authKey); err != nil {
		t.Fatalf("valid digest verification failed: %v", err)
	}
	parsed, err := ParseMessage(signed)
	if err != nil {
		t.Fatalf("parse signed message: %v", err)
	}
	if !bytes.Equal(parsed.Security.AuthenticationParameters, wantDigest) {
		t.Fatal("parsed authentication parameters differ from backfilled digest")
	}

	t.Run("tampered payload", func(t *testing.T) {
		tampered := append([]byte(nil), signed...)
		tampered[len(tampered)-1] ^= 0xff
		if err := VerifyWire(tampered, authKey); err != ErrAuthDigestMismatch {
			t.Fatalf("tampered payload verify error = %v, want ErrAuthDigestMismatch", err)
		}
	})

	t.Run("tampered digest", func(t *testing.T) {
		tampered := append([]byte(nil), signed...)
		tampered[offset] ^= 0x01
		if err := VerifyWire(tampered, authKey); err != ErrAuthDigestMismatch {
			t.Fatalf("tampered digest verify error = %v, want ErrAuthDigestMismatch", err)
		}
	})

	t.Run("wrong key", func(t *testing.T) {
		if err := VerifyWire(signed, bytes.Repeat([]byte("x"), 32)); err != ErrAuthDigestMismatch {
			t.Fatalf("wrong key verify error = %v, want ErrAuthDigestMismatch", err)
		}
	})
}

func TestMarshalSignedAndVerifyConvenience(t *testing.T) {
	key := DeriveLocalizedKeySHA256("passphrase", []byte("engine"))
	message := &Message{
		MessageID: 1,
		Flags:     Flags(LevelAuthNoPriv, false),
		Security: SecurityParameters{
			AuthoritativeEngineID:    []byte("engine"),
			AuthoritativeEngineBoots: 1,
			AuthoritativeEngineTime:  1,
			UserName:                 "user",
		},
		PlainScopedPDU: testScopedGet(t, 1),
	}
	wire, err := message.MarshalSigned(key)
	if err != nil {
		t.Fatalf("MarshalSigned: %v", err)
	}
	if err := VerifyWire(wire, key); err != nil {
		t.Fatalf("MarshalSigned output did not verify: %v", err)
	}
}
