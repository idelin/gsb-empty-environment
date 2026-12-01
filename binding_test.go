package openpgp

import (
	"bytes"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"encoding/binary"
	"errors"
	"testing"
)

type bindingFixture struct {
	primaryPacket Packet
	subkeyPacket  Packet
	primary       *PublicKey
	subkey        *PublicKey
	binding       Packet
	parsed        *Signature
	created       uint32
}

func newBindingFixture(t *testing.T) bindingFixture {
	t.Helper()
	const created = uint32(1700000000)
	primaryPriv, err := rsa.GenerateKey(rand.Reader, 1024)
	if err != nil {
		t.Fatal(err)
	}
	subkeyPriv, err := rsa.GenerateKey(rand.Reader, 1024)
	if err != nil {
		t.Fatal(err)
	}
	primaryPacket := rsaKeyPacket(t, TagPublicKey, &primaryPriv.PublicKey, created)
	subkeyPacket := rsaKeyPacket(t, TagPublicSubkey, &subkeyPriv.PublicKey, created)
	primary, err := ParsePublicKey(primaryPacket)
	if err != nil {
		t.Fatal(err)
	}
	subkey, err := ParsePublicKey(subkeyPacket)
	if err != nil {
		t.Fatal(err)
	}
	signed, err := SignedKeyBindingData(primaryPacket, subkeyPacket)
	if err != nil {
		t.Fatal(err)
	}

	embeddedPacket, _ := buildV4Signature(t, signed, v4SigSpec{
		Type: SigTypePrimaryKeyBinding,
		Hashed: [][]byte{
			creationTimeSubpacket(created),
			issuerFingerprintSubpacket(subkey),
		},
		Signer: subkeyPriv,
	})
	bindingPacket, parsed := buildV4Signature(t, signed, v4SigSpec{
		Type: SigTypeSubkeyBinding,
		Hashed: [][]byte{
			creationTimeSubpacket(created),
			keyFlagsSubpacket(KeyFlagSign),
			issuerFingerprintSubpacket(primary),
			embeddedSubpacket(embeddedPacket.Body),
		},
		Signer: primaryPriv,
	})
	return bindingFixture{
		primaryPacket: primaryPacket,
		subkeyPacket:  subkeyPacket,
		primary:       primary,
		subkey:        subkey,
		binding:       bindingPacket,
		parsed:        parsed,
		created:       created,
	}
}

func TestValidPublicSubkeyBinding(t *testing.T) {
	f := newBindingFixture(t)
	if !f.parsed.KeyFlags.CanSign() || len(f.parsed.EmbeddedSignatures) != 1 {
		t.Fatalf("trust fields not parsed: flags=%x embedded=%d", f.parsed.KeyFlags, len(f.parsed.EmbeddedSignatures))
	}
	if err := ValidateSubkeyBindingAt(f.primaryPacket, f.subkeyPacket, f.binding, testTime(f.created)); err != nil {
		t.Fatalf("valid binding rejected: %v", err)
	}
}

func TestSigningSubkeyWithoutEmbeddedBindingRejected(t *testing.T) {
	f := newBindingFixture(t)
	if err := ValidateSubkeyBindingAt(f.primaryPacket, f.subkeyPacket, f.binding, testTime(f.created)); err != nil {
		t.Fatalf("control binding: %v", err)
	}
	malicious := bindingWithoutEmbedded(t)
	if err := ValidateSubkeyBindingAt(malicious.primaryPacket, malicious.subkeyPacket, malicious.binding, testTime(malicious.created)); !errors.Is(err, ErrMissingPrimaryKeyBinding) {
		t.Fatalf("missing 0x19 error = %v", err)
	}
}

func bindingWithoutEmbedded(t *testing.T) bindingFixture {
	t.Helper()
	const created = uint32(1700000100)
	primaryPriv, err := rsa.GenerateKey(rand.Reader, 1024)
	if err != nil {
		t.Fatal(err)
	}
	subkeyPriv, err := rsa.GenerateKey(rand.Reader, 1024)
	if err != nil {
		t.Fatal(err)
	}
	primaryPacket := rsaKeyPacket(t, TagPublicKey, &primaryPriv.PublicKey, created)
	subkeyPacket := rsaKeyPacket(t, TagPublicSubkey, &subkeyPriv.PublicKey, created)
	primary, _ := ParsePublicKey(primaryPacket)
	signed, _ := SignedKeyBindingData(primaryPacket, subkeyPacket)
	bindingPacket, parsed := buildV4Signature(t, signed, v4SigSpec{
		Type: SigTypeSubkeyBinding,
		Hashed: [][]byte{
			creationTimeSubpacket(created),
			keyFlagsSubpacket(KeyFlagSign),
			issuerFingerprintSubpacket(primary),
		},
		Signer: primaryPriv,
	})
	return bindingFixture{
		primaryPacket: primaryPacket,
		subkeyPacket:  subkeyPacket,
		primary:       primary,
		binding:       bindingPacket,
		parsed:        parsed,
		created:       created,
	}
}

func TestForgedEmbeddedBindingRejected(t *testing.T) {
	const created = uint32(1700000200)
	primaryPriv, _ := rsa.GenerateKey(rand.Reader, 1024)
	subkeyPriv, _ := rsa.GenerateKey(rand.Reader, 1024)
	attackerPriv, _ := rsa.GenerateKey(rand.Reader, 1024)
	primaryPacket := rsaKeyPacket(t, TagPublicKey, &primaryPriv.PublicKey, created)
	subkeyPacket := rsaKeyPacket(t, TagPublicSubkey, &subkeyPriv.PublicKey, created)
	primary, _ := ParsePublicKey(primaryPacket)
	subkey, _ := ParsePublicKey(subkeyPacket)
	signed, _ := SignedKeyBindingData(primaryPacket, subkeyPacket)

	forgedEmbedded, _ := buildV4Signature(t, signed, v4SigSpec{
		Type: SigTypePrimaryKeyBinding,
		Hashed: [][]byte{
			creationTimeSubpacket(created),
			issuerFingerprintSubpacket(subkey),
		},
		Signer: attackerPriv,
	})
	bindingPacket, _ := buildV4Signature(t, signed, v4SigSpec{
		Type: SigTypeSubkeyBinding,
		Hashed: [][]byte{
			creationTimeSubpacket(created),
			keyFlagsSubpacket(KeyFlagSign),
			issuerFingerprintSubpacket(primary),
			embeddedSubpacket(forgedEmbedded.Body),
		},
		Signer: primaryPriv,
	})
	err := ValidateSubkeyBindingAt(primaryPacket, subkeyPacket, bindingPacket, testTime(created))
	if !errors.Is(err, ErrInvalidPrimaryKeyBinding) {
		t.Fatalf("forged reverse binding error = %v", err)
	}
}

func TestUnhashedTrustFieldsRejected(t *testing.T) {
	const created = uint32(1700000300)
	primaryPriv, _ := rsa.GenerateKey(rand.Reader, 1024)
	subkeyPriv, _ := rsa.GenerateKey(rand.Reader, 1024)
	primaryPacket := rsaKeyPacket(t, TagPublicKey, &primaryPriv.PublicKey, created)
	subkeyPacket := rsaKeyPacket(t, TagPublicSubkey, &subkeyPriv.PublicKey, created)
	primary, _ := ParsePublicKey(primaryPacket)
	subkey, _ := ParsePublicKey(subkeyPacket)
	signed, _ := SignedKeyBindingData(primaryPacket, subkeyPacket)

	embedded, _ := buildV4Signature(t, signed, v4SigSpec{
		Type: SigTypePrimaryKeyBinding,
		Hashed: [][]byte{
			creationTimeSubpacket(created),
			issuerFingerprintSubpacket(subkey),
		},
		Signer: subkeyPriv,
	})
	forgedExpiration := subpacket(SubpacketKeyExpirationTime, uint32Bytes(60))
	forgedFlags := keyFlagsSubpacket(KeyFlagEncryptStorage)
	bindingPacket, parsed := buildV4Signature(t, signed, v4SigSpec{
		Type: SigTypeSubkeyBinding,
		Hashed: [][]byte{
			creationTimeSubpacket(created),
			keyFlagsSubpacket(KeyFlagSign),
			issuerFingerprintSubpacket(primary),
			embeddedSubpacket(embedded.Body),
		},
		Unhashed: [][]byte{forgedExpiration, forgedFlags},
		Signer:   primaryPriv,
	})
	if parsed.KeyExpiration != 0 || !parsed.KeyFlags.CanSign() {
		t.Fatalf("unhashed data leaked into trust fields: exp=%d flags=%x", parsed.KeyExpiration, parsed.KeyFlags)
	}
	if len(parsed.UnhashedTrustFields) != 2 {
		t.Fatalf("unhashed trust violations = %v", parsed.UnhashedTrustFields)
	}
	err := ValidateSubkeyBindingAt(primaryPacket, subkeyPacket, bindingPacket, testTime(created))
	if !errors.Is(err, ErrUnhashedTrustField) {
		t.Fatalf("unhashed injection error = %v", err)
	}
}

func TestV6SignatureAndPublicKey(t *testing.T) {
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	const created = uint32(1700000400)
	keyBody := []byte{6, 0, 0, 0, 0, byte(PubKeyEd25519), 0, 0, 0, 32}
	binary.BigEndian.PutUint32(keyBody[1:5], created)
	keyBody = append(keyBody, pub...)
	keyPacket := Packet{Tag: TagPublicKey, Body: keyBody}
	key, err := ParsePublicKey(keyPacket)
	if err != nil {
		t.Fatalf("parse v6 Ed25519 key: %v", err)
	}
	if len(key.Fingerprint) != 32 {
		t.Fatalf("v6 fingerprint length %d", len(key.Fingerprint))
	}
	signed, err := SignedDirectKeyData(keyPacket)
	if err != nil {
		t.Fatal(err)
	}
	salt := bytes.Repeat([]byte{0x5a}, 16)
	hashed := append(creationTimeSubpacket(created), issuerFingerprintSubpacket(key)...)
	header := []byte{6, byte(SigTypeDirectKey), byte(PubKeyEd25519), byte(HashSHA256), 0, 0, 0, byte(len(hashed))}
	header = append(header, hashed...)
	h := sha256.New()
	h.Write(salt)
	h.Write(signed)
	h.Write(header)
	h.Write([]byte{6, 0xff})
	var count [4]byte
	binary.BigEndian.PutUint32(count[:], uint32(len(header)+len(salt)))
	h.Write(count[:])
	digest := h.Sum(nil)
	rawSig := ed25519.Sign(priv, digest)

	body := append([]byte(nil), header...)
	body = append(body, 0, 0, 0, 0)
	body = append(body, digest[:2]...)
	body = append(body, byte(len(salt)))
	body = append(body, salt...)
	body = append(body, rawSig...)
	sigPacket := Packet{Tag: TagSignature, Body: body}
	sig, err := ParseSignaturePacket(sigPacket)
	if err != nil {
		t.Fatalf("parse v6 signature: %v", err)
	}
	if err := sig.Verify(signed, key); err != nil {
		t.Fatalf("verify v6 signature: %v", err)
	}
}

func TestPublicKeyringGroupingAndValidation(t *testing.T) {
	f := newBindingFixture(t)
	var block []byte
	block = append(block, encodeNewPacket(f.primaryPacket.Tag, f.primaryPacket.Body)...)
	block = append(block, encodeNewPacket(TagUserID, []byte("alice@example.test"))...)
	block = append(block, encodeNewPacket(f.subkeyPacket.Tag, f.subkeyPacket.Body)...)
	block = append(block, encodeNewPacket(f.binding.Tag, f.binding.Body)...)

	kr, err := ParseKeyring(block)
	if err != nil {
		t.Fatalf("parse keyring: %v", err)
	}
	if len(kr.Entities) != 1 || len(kr.Entities[0].Subkeys) != 1 ||
		len(kr.Entities[0].UserIDs) != 1 {
		t.Fatalf("unexpected keyring grouping: %+v", kr)
	}
	if err := kr.Validate(); err != nil {
		t.Fatalf("validate keyring: %v", err)
	}
}
