package hip

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"testing"
)

func TestECDHAndKEYMATAgreement(t *testing.T) {
	alice, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	bob, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	aliceID, err := NewHostIdentity(alice)
	if err != nil {
		t.Fatal(err)
	}
	bobID, err := NewHostIdentity(bob)
	if err != nil {
		t.Fatal(err)
	}
	ab, err := ECDHSharedSecret(alice, &bob.PublicKey)
	if err != nil {
		t.Fatal(err)
	}
	ba, err := ECDHSharedSecret(bob, &alice.PublicKey)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(ab, ba) {
		t.Fatalf("ECDH shared secrets differ")
	}
	if len(ab) != 32 {
		t.Fatalf("shared secret length = %d", len(ab))
	}
	keysAB, err := DeriveKeys(ab, aliceID.HIT, bobID.HIT)
	if err != nil {
		t.Fatal(err)
	}
	keysBA, err := DeriveKeys(ba, aliceID.HIT, bobID.HIT)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(keysAB.Raw, keysBA.Raw) {
		t.Fatalf("KEYMAT differs by role order")
	}
	if !bytes.Equal(keysAB.InitiatorToResponderIntegrity, keysBA.InitiatorToResponderIntegrity) {
		t.Fatalf("directional integrity keys differ")
	}
	other, err := GenerateHostIdentity()
	if err != nil {
		t.Fatal(err)
	}
	keysOther, err := DeriveKeys(ab, aliceID.HIT, other.HIT)
	if err != nil {
		t.Fatal(err)
	}
	if bytes.Equal(keysAB.Raw, keysOther.Raw) {
		t.Fatalf("KEYMAT did not bind the HIT pair")
	}
}

func TestECDSASignatureAndHMAC(t *testing.T) {
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	msg := []byte("HIP signed prefix")
	sig, err := SignECDSA(key, msg, rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	if !VerifyECDSA(&key.PublicKey, msg, sig) {
		t.Fatalf("valid signature rejected")
	}
	msg[0] ^= 1
	if VerifyECDSA(&key.PublicKey, msg, sig) {
		t.Fatalf("signature accepted modified data")
	}
	mac := HMACSHA256([]byte("key"), []byte("data"))
	if !bytes.Equal(mac, HMACSHA256([]byte("key"), []byte("data"))) {
		t.Fatalf("HMAC is not deterministic")
	}
	if bytes.Equal(mac, HMACSHA256([]byte("key2"), []byte("data"))) {
		t.Fatalf("HMAC did not bind key")
	}
}

func TestDiffieHellmanParameterEncoding(t *testing.T) {
	pub, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	raw, err := EncodePublicKey(&pub.PublicKey)
	if err != nil {
		t.Fatal(err)
	}
	value, err := DiffieHellmanValue(DHGroupP256, raw)
	if err != nil {
		t.Fatal(err)
	}
	group, got, err := ParseDiffieHellmanValue(value)
	if err != nil {
		t.Fatal(err)
	}
	if group != DHGroupP256 || !bytes.Equal(got, raw) {
		t.Fatalf("DH parameter round trip mismatch")
	}
	bad := append([]byte(nil), value...)
	bad[1]++
	if _, _, err := ParseDiffieHellmanValue(bad); err == nil {
		t.Fatalf("DH length mismatch accepted")
	}
}
