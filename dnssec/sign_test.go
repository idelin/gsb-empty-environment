package dnssec

import (
	"bytes"
	"crypto"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"errors"
	"testing"
)

func TestRRSIGStandardAlgorithms(t *testing.T) {
	now := testNow()
	inception, expiration := testValidityTimes()
	zone := mustEncodeTest(t, "example.")
	owner := mustEncodeTest(t, "www.example.")

	runCase := func(t *testing.T, algorithm uint8, publicKeyWire []byte, sign func([]byte) []byte) {
		t.Helper()
		dnskeyRData := []byte{0x01, 0x00, 0x03, algorithm}
		dnskeyRData = append(dnskeyRData, publicKeyWire...)
		key := &DNSKEY{
			Flags:     DNSKEYFlagZone,
			Protocol:  3,
			Algorithm: algorithm,
			PublicKey: publicKeyWire,
			KeyTag:    DNSKEYKeyTag(dnskeyRData),
		}
		aRR := &RR{
			NameWire: owner, Type: TypeA, Class: ClassIN, TTL: 300,
			RData: []byte{192, 0, 2, 1},
		}
		rrsigRR := &RR{NameWire: owner, Class: ClassIN}
		sig := &RRSIG{
			TypeCovered: TypeA, Algorithm: algorithm, Labels: 2,
			OriginalTTL: 300, Expiration: expiration, Inception: inception,
			KeyTag: key.KeyTag, SignerWire: zone,
		}
		input, _, _, err := BuildSignatureInput(nil, rrsigRR, sig, []*RR{aRR})
		if err != nil {
			t.Fatalf("BuildSignatureInput: %v", err)
		}
		sig.Signature = sign(input)
		result, err := VerifyRRSIG(nil, rrsigRR, sig, []*RR{aRR}, key, now)
		if err != nil {
			t.Fatalf("VerifyRRSIG %d: %v", algorithm, err)
		}
		if len(result.Input) == 0 || !bytes.Equal(result.SignedOwner, owner) {
			t.Fatalf("unexpected verification result: %+v", result)
		}

		tampered := append([]byte(nil), sig.Signature...)
		tampered[0] ^= 0xff
		sig.Signature = tampered
		if _, err := VerifyRRSIG(nil, rrsigRR, sig, []*RR{aRR}, key, now); !errors.Is(err, ErrBadSignature) {
			t.Fatalf("tampered signature error = %v, want ErrBadSignature", err)
		}
	}

	t.Run("RSASHA256", func(t *testing.T) {
		key, err := rsa.GenerateKey(rand.Reader, 2048)
		if err != nil {
			t.Fatal(err)
		}
		publicWire := rsaPublicKeyWire(&key.PublicKey)
		sign := func(input []byte) []byte {
			digest := sha256.Sum256(input)
			signature, err := rsa.SignPKCS1v15(rand.Reader, key, crypto.SHA256, digest[:])
			if err != nil {
				t.Fatalf("RSA sign: %v", err)
			}
			return signature
		}
		runCase(t, AlgRSASHA256, publicWire, sign)
	})

	t.Run("ECDSAP256SHA256", func(t *testing.T) {
		key := newECDSAKey(t, AlgECDSAP256SHA256)
		publicWire := ecdsaPublicKeyWire(&key.PublicKey, 32)
		sign := func(input []byte) []byte { return signECDSAInput(t, key, input, 32) }
		runCase(t, AlgECDSAP256SHA256, publicWire, sign)
	})

	t.Run("ECDSAP384SHA384", func(t *testing.T) {
		key := newECDSAKey(t, AlgECDSAP384SHA384)
		publicWire := ecdsaPublicKeyWire(&key.PublicKey, 48)
		sign := func(input []byte) []byte { return signECDSAInput(t, key, input, 48) }
		runCase(t, AlgECDSAP384SHA384, publicWire, sign)
	})

	t.Run("ED25519", func(t *testing.T) {
		privateKey := newEd25519Key(t)
		publicKey := []byte(privateKey.Public().(ed25519.PublicKey))
		sign := func(input []byte) []byte { return ed25519.Sign(privateKey, input) }
		runCase(t, AlgED25519, publicKey, sign)
	})
}

func TestWeakAlgorithmsAreRejected(t *testing.T) {
	policy := DefaultAlgorithmPolicy()
	for _, algorithm := range []uint8{
		AlgRSAMD5,
		AlgDSA,
		AlgRSASHA1,
		AlgDSANSEC3SHA1,
		AlgRSASHA1NSEC3SHA1,
	} {
		if err := CheckAlgorithm(algorithm, policy); !errors.Is(err, ErrWeakAlgorithm) {
			t.Fatalf("CheckAlgorithm(%d) = %v, want ErrWeakAlgorithm", algorithm, err)
		}
	}

	sig := &RRSIG{Algorithm: AlgRSAMD5, KeyTag: 1}
	key := &DNSKEY{Algorithm: AlgRSAMD5}
	_, err := VerifyRRSIG(nil, &RR{NameWire: mustEncodeTest(t, "example.")}, sig, []*RR{{}}, key, testNow())
	if !errors.Is(err, ErrWeakAlgorithm) {
		t.Fatalf("VerifyRRSIG weak algorithm error = %v, want ErrWeakAlgorithm", err)
	}
}
