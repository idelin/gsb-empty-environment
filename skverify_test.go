package skverify

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"fmt"
	"math/big"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
)

const (
	testApplication = "ssh:bastion.example.com"
	testMessage     = "SSH-USERAUTH-REQUEST-session-id-and-challenge"
)

// golden vectors were produced independently: the challenge hex matches
// LibreSSL sha256 of the two application/message strings, the ECDSA
// signature was produced by LibreSSL/OpenSSL over the reconstructed
// challenge, and both public blobs were accepted by /usr/bin/ssh-keygen
// (OpenSSH 10.5) as ED25519-SK / ECDSA-SK keys.
const (
	goldenApp       = "ssh:example.com"
	goldenMessage   = "SSH-USERAUTH-CHALLENGE"
	goldenFlags     = byte(0x05)
	goldenCounter   = uint32(42)
	goldenChallenge = "7e6f69451805d58040621e21ad044df8150b38d97d40f94e54b105066240dccd" +
		"050000002a" +
		"8ed162ba1b3c51d4cf43566682a68d4f176a65f710bbe97b7d49e17a54493504"
	goldenEdPub = "23bc54912c1e6e92c4a86825c867e27ffdc555bffbd4244f17a26abfffee965d"
	goldenEdSig = "44df7cd5576f45ebb6cd790b1b20c56ac5c134f534d5ec915fe689e71972d9f1c" +
		"372bc93ce18a73068c6253bf6bc4c5726de2ab8cd2961f627fa5c545a6ff608"
	goldenECPoint = "04471c3e758c4904285bba7e53118ed0f524adeb0757d25bd2f8e7b0d76dfa714" +
		"cdd520f7aca8a8b917acc37f51de8f0c9bbe3ad858382e702dc25a12d09f7a858"
	goldenECR = "722f5a91aa89f4529589bd4b43efa6ab681a512c1b31186fbf841c05a0e5f329"
	goldenECS = "807c7c3602e1425ce2ac23e2aaeed337ba986e8a0a599d8558efdb8d662308c2"

	goldenEdFingerprint = "SHA256:xB5HeNLyy1gILsegBogtk8W3qIhd4rypRfGB5Ar4Ct8"
	goldenECFingerprint = "SHA256:SueOhgRsjWtvEbP+OeMMcbFs2asr4jZmXNYdRhTvjyA"
)

type testKeySet struct {
	edPrivate ed25519.PrivateKey
	edPublic  ed25519.PublicKey
	ecPrivate *ecdsa.PrivateKey
	ecPublic  *ecdsa.PublicKey
}

func newTestKeySet(t *testing.T) *testKeySet {
	t.Helper()
	edPublic, edPrivate, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatalf("generate ed25519 key: %v", err)
	}
	ecPrivate, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("generate P-256 key: %v", err)
	}
	return &testKeySet{
		edPrivate: edPrivate,
		edPublic:  edPublic,
		ecPrivate: ecPrivate,
		ecPublic:  &ecPrivate.PublicKey,
	}
}

func mustHex(t *testing.T, encoded string) []byte {
	t.Helper()
	raw, err := hex.DecodeString(encoded)
	if err != nil {
		t.Fatalf("decode hex %q: %v", encoded, err)
	}
	return raw
}

func p256UncompressedPoint(public *ecdsa.PublicKey) []byte {
	point := make([]byte, 0, p256PointSize)
	point = append(point, 0x04)
	point = append(point, public.X.FillBytes(make([]byte, p256CoordinateSize))...)
	point = append(point, public.Y.FillBytes(make([]byte, p256CoordinateSize))...)
	return point
}

func edPublicKeyBlob(t *testing.T, public ed25519.PublicKey, application string) []byte {
	t.Helper()
	key := &PublicKey{
		Type:        TypeSKEd25519,
		Application: application,
		Ed25519:     append([]byte(nil), public...),
	}
	blob, err := key.MarshalSSH()
	if err != nil {
		t.Fatalf("marshal ed public key: %v", err)
	}
	return blob
}

func ecPublicKeyBlob(t *testing.T, public *ecdsa.PublicKey, application string) []byte {
	t.Helper()
	key := &PublicKey{
		Type:        TypeSKECDSA,
		Application: application,
		Curve:       CurveNISTP256,
		Point:       p256UncompressedPoint(public),
	}
	blob, err := key.MarshalSSH()
	if err != nil {
		t.Fatalf("marshal ecdsa public key: %v", err)
	}
	return blob
}

// signEdFrame builds a canonical SK Ed25519 signature frame exactly as a
// spec-compliant hardware key + OpenSSH wrapping would.
func signEdFrame(t *testing.T, private ed25519.PrivateKey, application string, message []byte, flags byte, counter uint32) []byte {
	t.Helper()
	challenge := SignedChallengeData(application, flags, counter, message)
	signature := ed25519.Sign(private, challenge)
	frame := &SignatureFrame{
		Type:           TypeSKEd25519,
		InnerSignature: signature,
		Flags:          flags,
		Counter:        counter,
	}
	blob, err := frame.MarshalSSH()
	if err != nil {
		t.Fatalf("marshal ed frame: %v", err)
	}
	return blob
}

// signECFrame builds a canonical SK ECDSA frame: the device signs
// SHA256(challenge) with P-256 and the inner signature is the SSH mpint
// encoding of r and s.
func signECFrame(t *testing.T, private *ecdsa.PrivateKey, application string, message []byte, flags byte, counter uint32) []byte {
	t.Helper()
	challenge := SignedChallengeData(application, flags, counter, message)
	digest := sha256.Sum256(challenge)
	r, s, err := ecdsa.Sign(rand.Reader, private, digest[:])
	if err != nil {
		t.Fatalf("sign P-256 challenge: %v", err)
	}
	frame := &SignatureFrame{
		Type:           TypeSKECDSA,
		InnerSignature: EncodeECDSAInner(r, s),
		Flags:          flags,
		Counter:        counter,
	}
	blob, err := frame.MarshalSSH()
	if err != nil {
		t.Fatalf("marshal ec frame: %v", err)
	}
	return blob
}

func newTestPolicy(applications []string, store CounterStore) *Policy {
	return NewPolicy(applications, store)
}

func TestSignedChallengeDataMatchesGoldenVector(t *testing.T) {
	got := SignedChallengeData(goldenApp, goldenFlags, goldenCounter, []byte(goldenMessage))
	if len(got) != ChallengeDataSize {
		t.Fatalf("challenge length = %d, want %d", len(got), ChallengeDataSize)
	}
	if encoded := hex.EncodeToString(got); encoded != goldenChallenge {
		t.Fatalf("challenge hex mismatch:\n got %s\nwant %s", encoded, goldenChallenge)
	}

	// Cross-check the two embedded hashes against independently computed
	// SHA-256 values (the golden constants were derived with LibreSSL).
	appHash := sha256.Sum256([]byte(goldenApp))
	msgHash := sha256.Sum256([]byte(goldenMessage))
	if hex.EncodeToString(appHash[:]) != goldenChallenge[:64] {
		t.Fatal("application hash mismatch")
	}
	if hex.EncodeToString(msgHash[:]) != goldenChallenge[64+2+8:] {
		t.Fatal("message hash mismatch")
	}
}

func TestGoldenEd25519SignatureVerifies(t *testing.T) {
	key := &PublicKey{
		Type:        TypeSKEd25519,
		Application: goldenApp,
		Ed25519:     mustHex(t, goldenEdPub),
	}
	frame := &SignatureFrame{
		Type:           TypeSKEd25519,
		InnerSignature: mustHex(t, goldenEdSig),
		Flags:          goldenFlags,
		Counter:        goldenCounter,
	}
	if err := VerifySignature(key, frame, []byte(goldenMessage)); err != nil {
		t.Fatalf("golden Ed25519 signature rejected: %v", err)
	}
	fingerprint, err := key.FingerprintSHA256()
	if err != nil {
		t.Fatalf("fingerprint: %v", err)
	}
	if fingerprint != goldenEdFingerprint {
		t.Fatalf("ed fingerprint = %s, want %s (matches ssh-keygen)", fingerprint, goldenEdFingerprint)
	}
}

func TestGoldenECDSASignatureFromOpenSSLVerifies(t *testing.T) {
	r := new(big.Int).SetBytes(mustHex(t, goldenECR))
	s := new(big.Int).SetBytes(mustHex(t, goldenECS))
	key := &PublicKey{
		Type:        TypeSKECDSA,
		Application: goldenApp,
		Curve:       CurveNISTP256,
		Point:       mustHex(t, goldenECPoint),
	}
	frame := &SignatureFrame{
		Type:           TypeSKECDSA,
		InnerSignature: EncodeECDSAInner(r, s),
		Flags:          goldenFlags,
		Counter:        goldenCounter,
	}
	if err := VerifySignature(key, frame, []byte(goldenMessage)); err != nil {
		t.Fatalf("OpenSSL-produced P-256 signature rejected: %v", err)
	}
	fingerprint, err := key.FingerprintSHA256()
	if err != nil {
		t.Fatalf("fingerprint: %v", err)
	}
	if fingerprint != goldenECFingerprint {
		t.Fatalf("ec fingerprint = %s, want %s (matches ssh-keygen)", fingerprint, goldenECFingerprint)
	}

	// The same frame must pass the full policy with UV required (flags 0x05).
	policy := NewPolicy([]string{goldenApp}, NewMemoryCounterStore()).WithRequireUV()
	result, err := policy.Verify(key, frame, []byte(goldenMessage))
	if err != nil {
		t.Fatalf("policy verify golden ec frame: %v", err)
	}
	if result.Counter != goldenCounter || result.Flags != goldenFlags {
		t.Fatalf("unexpected result: %+v", result)
	}
}
func TestEd25519SKVerifyRoundTrip(t *testing.T) {
	keys := newTestKeySet(t)
	pubBlob := edPublicKeyBlob(t, keys.edPublic, testApplication)
	frameBlob := signEdFrame(t, keys.edPrivate, testApplication, []byte(testMessage), FlagUP|FlagUV, 7)

	pub, err := ParsePublicKey(pubBlob)
	if err != nil {
		t.Fatalf("ParsePublicKey: %v", err)
	}
	frame, err := ParseSignatureFrame(frameBlob)
	if err != nil {
		t.Fatalf("ParseSignatureFrame: %v", err)
	}
	if err := VerifySignature(pub, frame, []byte(testMessage)); err != nil {
		t.Fatalf("VerifySignature: %v", err)
	}

	store := NewMemoryCounterStore()
	policy := newTestPolicy([]string{testApplication}, store).WithRequireUV()
	result, err := policy.VerifyBlobs(pubBlob, frameBlob, []byte(testMessage))
	if err != nil {
		t.Fatalf("Policy.VerifyBlobs: %v", err)
	}
	if result.Application != testApplication || result.Counter != 7 || result.Flags != FlagUP|FlagUV {
		t.Fatalf("unexpected verification result: %+v", result)
	}
	if len(result.KeyID) != 64 {
		t.Fatalf("KeyID = %q, want 64 hex chars", result.KeyID)
	}
	if got := store.Snapshot()[result.KeyID]; got != 7 {
		t.Fatalf("store counter = %d, want 7", got)
	}

	// A subsequent frame with a higher counter verifies and persists.
	nextFrame := signEdFrame(t, keys.edPrivate, testApplication, []byte(testMessage), FlagUP|FlagUV, 8)
	if _, err := policy.VerifyBlobs(pubBlob, nextFrame, []byte(testMessage)); err != nil {
		t.Fatalf("second verify: %v", err)
	}
	if got := store.Snapshot()[result.KeyID]; got != 8 {
		t.Fatalf("store counter = %d, want 8", got)
	}
}

func TestECDSAP256SKVerifyRoundTrip(t *testing.T) {
	keys := newTestKeySet(t)
	pubBlob := ecPublicKeyBlob(t, keys.ecPublic, testApplication)
	frameBlob := signECFrame(t, keys.ecPrivate, testApplication, []byte(testMessage), FlagUP, 3)

	pub, err := ParsePublicKey(pubBlob)
	if err != nil {
		t.Fatalf("ParsePublicKey: %v", err)
	}
	frame, err := ParseSignatureFrame(frameBlob)
	if err != nil {
		t.Fatalf("ParseSignatureFrame: %v", err)
	}
	if frame.Type != TypeSKECDSA {
		t.Fatalf("frame type = %q", frame.Type)
	}
	if err := VerifySignature(pub, frame, []byte(testMessage)); err != nil {
		t.Fatalf("VerifySignature P-256: %v", err)
	}

	// Decode the inner SSH ECDSA blob explicitly and re-encode it.
	r, s, err := DecodeECDSAInner(frame.InnerSignature)
	if err != nil {
		t.Fatalf("DecodeECDSAInner: %v", err)
	}
	if !bytes.Equal(EncodeECDSAInner(r, s), frame.InnerSignature) {
		t.Fatal("ECDSA inner signature re-encoding is not canonical")
	}

	policy := newTestPolicy([]string{testApplication}, NewMemoryCounterStore())
	result, err := policy.VerifyBlobs(pubBlob, frameBlob, []byte(testMessage))
	if err != nil {
		t.Fatalf("Policy.VerifyBlobs: %v", err)
	}
	if result.Counter != 3 {
		t.Fatalf("counter = %d, want 3", result.Counter)
	}
}

func TestAuthorizedKeysLineInterop(t *testing.T) {
	keys := newTestKeySet(t)
	pubBlob := ecPublicKeyBlob(t, keys.ecPublic, testApplication)
	line := TypeSKECDSA + " " + base64.StdEncoding.EncodeToString(pubBlob) + " alice@bastion\n"
	fields := strings.Fields(line)
	if len(fields) != 3 {
		t.Fatalf("authorized_keys line has %d fields", len(fields))
	}
	decoded, err := base64.StdEncoding.DecodeString(fields[1])
	if err != nil {
		t.Fatalf("base64 decode: %v", err)
	}
	pub, err := ParsePublicKey(decoded)
	if err != nil {
		t.Fatalf("parse authorized_keys blob: %v", err)
	}
	if pub.Type != TypeSKECDSA || pub.Application != testApplication {
		t.Fatalf("parsed key mismatch: %+v", pub)
	}
	if !bytes.Equal(pub.Point, p256UncompressedPoint(keys.ecPublic)) {
		t.Fatal("point round-trip mismatch")
	}
}

func TestSignatureVerificationRejectsTampering(t *testing.T) {
	keys := newTestKeySet(t)
	message := []byte(testMessage)

	t.Run("ed25519 wrong message", func(t *testing.T) {
		pub := mustParse(t, edPublicKeyBlob(t, keys.edPublic, testApplication))
		frame := mustParseFrame(t, signEdFrame(t, keys.edPrivate, testApplication, message, FlagUP, 1))
		err := VerifySignature(pub, frame, []byte("different-challenge"))
		if !errors.Is(err, ErrSignatureInvalid) {
			t.Fatalf("want ErrSignatureInvalid, got %v", err)
		}
	})

	t.Run("ed25519 tampered signature byte", func(t *testing.T) {
		pub := mustParse(t, edPublicKeyBlob(t, keys.edPublic, testApplication))
		frame := mustParseFrame(t, signEdFrame(t, keys.edPrivate, testApplication, message, FlagUP, 1))
		frame.InnerSignature[0] ^= 0xff
		err := VerifySignature(pub, frame, message)
		if !errors.Is(err, ErrSignatureInvalid) {
			t.Fatalf("want ErrSignatureInvalid, got %v", err)
		}
	})

	t.Run("ed25519 application mismatch", func(t *testing.T) {
		pub := mustParse(t, edPublicKeyBlob(t, keys.edPublic, "ssh:key-application"))
		frame := mustParseFrame(t, signEdFrame(t, keys.edPrivate, "ssh:signed-application", message, FlagUP, 1))
		err := VerifySignature(pub, frame, message)
		if !errors.Is(err, ErrSignatureInvalid) {
			t.Fatalf("want ErrSignatureInvalid, got %v", err)
		}
	})

	t.Run("ecdsa wrong message", func(t *testing.T) {
		pub := mustParse(t, ecPublicKeyBlob(t, keys.ecPublic, testApplication))
		frame := mustParseFrame(t, signECFrame(t, keys.ecPrivate, testApplication, message, FlagUP, 1))
		err := VerifySignature(pub, frame, []byte("another message"))
		if !errors.Is(err, ErrSignatureInvalid) {
			t.Fatalf("want ErrSignatureInvalid, got %v", err)
		}
	})

	t.Run("ecdsa tampered r", func(t *testing.T) {
		pub := mustParse(t, ecPublicKeyBlob(t, keys.ecPublic, testApplication))
		frame := mustParseFrame(t, signECFrame(t, keys.ecPrivate, testApplication, message, FlagUP, 1))
		r, s, err := DecodeECDSAInner(frame.InnerSignature)
		if err != nil {
			t.Fatal(err)
		}
		r.Add(r, big.NewInt(1))
		frame.InnerSignature = EncodeECDSAInner(r, s)
		err = VerifySignature(pub, frame, message)
		if !errors.Is(err, ErrSignatureInvalid) {
			t.Fatalf("want ErrSignatureInvalid, got %v", err)
		}
	})

	t.Run("type mismatch", func(t *testing.T) {
		edPub := mustParse(t, edPublicKeyBlob(t, keys.edPublic, testApplication))
		ecFrame := mustParseFrame(t, signECFrame(t, keys.ecPrivate, testApplication, message, FlagUP, 1))
		err := VerifySignature(edPub, ecFrame, message)
		if !errors.Is(err, ErrKeyTypeMismatch) {
			t.Fatalf("want ErrKeyTypeMismatch, got %v", err)
		}
	})
}

func TestPolicyApplicationWhitelist(t *testing.T) {
	keys := newTestKeySet(t)
	pubBlob := edPublicKeyBlob(t, keys.edPublic, "ssh:bastion.example.com")
	frameBlob := signEdFrame(t, keys.edPrivate, "ssh:bastion.example.com", []byte(testMessage), FlagUP, 1)

	policy := NewPolicy([]string{"ssh:bastion.example.com"}, NewMemoryCounterStore())
	if _, err := policy.VerifyBlobs(pubBlob, frameBlob, []byte(testMessage)); err != nil {
		t.Fatalf("whitelisted application rejected: %v", err)
	}

	// Exact match only: lookalike and suffix variants must be rejected.
	for _, bad := range []string{
		"ssh:bastion.example.com.evil",
		"ssh:evil.bastion.example.com",
		"SSH:bastion.example.com",
		"",
	} {
		badPolicy := NewPolicy([]string{bad}, NewMemoryCounterStore())
		_, err := badPolicy.VerifyBlobs(pubBlob, frameBlob, []byte(testMessage))
		if !errors.Is(err, ErrApplicationNotAllowed) {
			t.Fatalf("application %q: want ErrApplicationNotAllowed, got %v", bad, err)
		}
	}

	// A policy with no whitelist entries fails closed.
	emptyPolicy := NewPolicy(nil, NewMemoryCounterStore())
	if _, err := emptyPolicy.VerifyBlobs(pubBlob, frameBlob, []byte(testMessage)); !errors.Is(err, ErrApplicationNotAllowed) {
		t.Fatalf("empty whitelist: want ErrApplicationNotAllowed, got %v", err)
	}

	// The constructor copies the whitelist slice.
	apps := []string{"ssh:bastion.example.com"}
	copied := NewPolicy(apps, nil)
	apps[0] = "ssh:attacker.example"
	if !copied.applicationAllowed("ssh:bastion.example.com") {
		t.Fatal("NewPolicy did not copy the whitelist slice")
	}
}

func TestPolicyFlagsMissingUPAndUV(t *testing.T) {
	keys := newTestKeySet(t)
	message := []byte(testMessage)
	pubEd := edPublicKeyBlob(t, keys.edPublic, testApplication)
	pubEC := ecPublicKeyBlob(t, keys.ecPublic, testApplication)

	flagCases := []struct {
		name      string
		flags     byte
		requireUV bool
		wantError error
	}{
		{name: "no flags", flags: 0x00, requireUV: false, wantError: ErrUPRequired},
		{name: "reserved bit only", flags: 0x02, requireUV: false, wantError: ErrUPRequired},
		{name: "UV without UP", flags: FlagUV, requireUV: false, wantError: ErrUPRequired},
		{name: "UP only accepted", flags: FlagUP, requireUV: false, wantError: nil},
		{name: "UP+UV accepted", flags: FlagUP | FlagUV, requireUV: true, wantError: nil},
		{name: "UP without UV when required", flags: FlagUP, requireUV: true, wantError: ErrUVRequired},
		{name: "UV-only when UV required still misses UP", flags: FlagUV, requireUV: true, wantError: ErrUPRequired},
	}

	for _, tc := range flagCases {
		t.Run("ed25519/"+tc.name, func(t *testing.T) {
			frame := signEdFrame(t, keys.edPrivate, testApplication, message, tc.flags, 1)
			policy := NewPolicy([]string{testApplication}, NewMemoryCounterStore())
			policy.RequireUV = tc.requireUV
			_, err := policy.VerifyBlobs(pubEd, frame, message)
			if tc.wantError == nil {
				if err != nil {
					t.Fatalf("expected success, got %v", err)
				}
			} else if !errors.Is(err, tc.wantError) {
				t.Fatalf("want %v, got %v", tc.wantError, err)
			}
		})
		t.Run("ecdsa/"+tc.name, func(t *testing.T) {
			frame := signECFrame(t, keys.ecPrivate, testApplication, message, tc.flags, 1)
			policy := NewPolicy([]string{testApplication}, NewMemoryCounterStore())
			policy.RequireUV = tc.requireUV
			_, err := policy.VerifyBlobs(pubEC, frame, message)
			if tc.wantError == nil {
				if err != nil {
					t.Fatalf("expected success, got %v", err)
				}
			} else if !errors.Is(err, tc.wantError) {
				t.Fatalf("want %v, got %v", tc.wantError, err)
			}
		})
	}

	// CheckFlags unit table.
	if err := CheckFlags(0x00, false); !errors.Is(err, ErrUPRequired) {
		t.Fatalf("CheckFlags(0x00) = %v", err)
	}
	if err := CheckFlags(FlagUP, true); !errors.Is(err, ErrUVRequired) {
		t.Fatalf("CheckFlags(UP, requireUV) = %v", err)
	}
	if err := CheckFlags(FlagUP|FlagUV, true); err != nil {
		t.Fatalf("CheckFlags(UP|UV, true) = %v", err)
	}
}

func TestCounterStrictIncreaseBlocksRollback(t *testing.T) {
	keys := newTestKeySet(t)
	message := []byte(testMessage)
	pubBlob := edPublicKeyBlob(t, keys.edPublic, testApplication)
	store := NewMemoryCounterStore()
	policy := NewPolicy([]string{testApplication}, store)

	accept := func(counter uint32) {
		t.Helper()
		frame := signEdFrame(t, keys.edPrivate, testApplication, message, FlagUP, counter)
		result, err := policy.VerifyBlobs(pubBlob, frame, message)
		if err != nil {
			t.Fatalf("counter %d should be accepted: %v", counter, err)
		}
		if result.Counter != counter {
			t.Fatalf("result counter = %d", result.Counter)
		}
	}
	reject := func(counter uint32) {
		t.Helper()
		frame := signEdFrame(t, keys.edPrivate, testApplication, message, FlagUP, counter)
		_, err := policy.VerifyBlobs(pubBlob, frame, message)
		if !errors.Is(err, ErrCounterReplay) {
			t.Fatalf("counter %d should be blocked as replay/rollback, got %v", counter, err)
		}
	}

	// First sighting accepts any counter (including 0), then strict increase.
	accept(0)
	accept(1)
	accept(2)
	accept(5)

	// Equal and lower counters are clone/replay attempts.
	reject(5)
	reject(4)
	reject(0)

	// The stored high-water mark is unchanged by rejected frames.
	keyID, err := mustParse(t, pubBlob).KeyID()
	if err != nil {
		t.Fatal(err)
	}
	if got := store.Snapshot()[keyID]; got != 5 {
		t.Fatalf("stored counter = %d, want 5 after rejected rollbacks", got)
	}

	// A higher counter is accepted again.
	accept(6)
	if got := store.Snapshot()[keyID]; got != 6 {
		t.Fatalf("stored counter = %d, want 6", got)
	}

	// A different key has an independent counter timeline.
	other := newTestKeySet(t)
	otherBlob := ecPublicKeyBlob(t, other.ecPublic, testApplication)
	otherFrame := signECFrame(t, other.ecPrivate, testApplication, message, FlagUP, 1)
	if _, err := policy.VerifyBlobs(otherBlob, otherFrame, message); err != nil {
		t.Fatalf("different key with counter 1 should be independent: %v", err)
	}
}

func TestCounterFileStorePersistsAcrossRestart(t *testing.T) {
	keys := newTestKeySet(t)
	message := []byte(testMessage)
	pubBlob := edPublicKeyBlob(t, keys.edPublic, testApplication)
	counterPath := filepath.Join(t.TempDir(), "sk-counters.json")

	store1, err := NewFileCounterStore(counterPath)
	if err != nil {
		t.Fatalf("NewFileCounterStore: %v", err)
	}
	policy1 := NewPolicy([]string{testApplication}, store1)
	for _, counter := range []uint32{10, 11} {
		frame := signEdFrame(t, keys.edPrivate, testApplication, message, FlagUP, counter)
		if _, err := policy1.VerifyBlobs(pubBlob, frame, message); err != nil {
			t.Fatalf("persisted verify counter %d: %v", counter, err)
		}
	}

	content, err := os.ReadFile(counterPath)
	if err != nil {
		t.Fatalf("counter file not written: %v", err)
	}
	keyID, err := mustParse(t, pubBlob).KeyID()
	if err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(string(content), keyID) || !strings.Contains(string(content), `"version": 1`) {
		t.Fatalf("counter file does not reference key id/version:\n%s", content)
	}

	// Simulate service restart: reload the durable store from disk.
	store2, err := NewFileCounterStore(counterPath)
	if err != nil {
		t.Fatalf("reload counter store: %v", err)
	}
	policy2 := NewPolicy([]string{testApplication}, store2)

	rollback := signEdFrame(t, keys.edPrivate, testApplication, message, FlagUP, 11)
	if _, err := policy2.VerifyBlobs(pubBlob, rollback, message); !errors.Is(err, ErrCounterReplay) {
		t.Fatalf("post-restart rollback must be blocked, got %v", err)
	}
	older := signEdFrame(t, keys.edPrivate, testApplication, message, FlagUP, 9)
	if _, err := policy2.VerifyBlobs(pubBlob, older, message); !errors.Is(err, ErrCounterReplay) {
		t.Fatalf("post-restart older counter must be blocked, got %v", err)
	}

	higher := signEdFrame(t, keys.edPrivate, testApplication, message, FlagUP, 12)
	if _, err := policy2.VerifyBlobs(pubBlob, higher, message); err != nil {
		t.Fatalf("post-restart higher counter accepted: %v", err)
	}

	// A corrupt counter file fails construction rather than resetting state.
	corruptPath := filepath.Join(t.TempDir(), "corrupt.json")
	if err := os.WriteFile(corruptPath, []byte("{not-json"), 0o600); err != nil {
		t.Fatal(err)
	}
	if _, err := NewFileCounterStore(corruptPath); !errors.Is(err, ErrCounterStore) {
		t.Fatalf("corrupt store: want ErrCounterStore, got %v", err)
	}
}

type failingCounterStore struct {
	getErr error
	setErr error
}

func (s *failingCounterStore) Get(string) (uint32, bool, error) {
	return 0, false, s.getErr
}
func (s *failingCounterStore) Set(string, uint32) error { return s.setErr }

func TestCounterStoreFailClosed(t *testing.T) {
	keys := newTestKeySet(t)
	message := []byte(testMessage)
	pubBlob := edPublicKeyBlob(t, keys.edPublic, testApplication)
	frameBlob := signEdFrame(t, keys.edPrivate, testApplication, message, FlagUP, 1)

	getFailure := NewPolicy([]string{testApplication}, &failingCounterStore{getErr: errors.New("disk gone")})
	if _, err := getFailure.VerifyBlobs(pubBlob, frameBlob, message); !errors.Is(err, ErrCounterStore) {
		t.Fatalf("Get failure: want ErrCounterStore, got %v", err)
	}

	setFailure := NewPolicy([]string{testApplication}, &failingCounterStore{setErr: errors.New("disk full")})
	if _, err := setFailure.VerifyBlobs(pubBlob, frameBlob, message); !errors.Is(err, ErrCounterStore) {
		t.Fatalf("Set failure: want ErrCounterStore, got %v", err)
	}
}

func TestWireStrictParsingRejectsMalformedFrames(t *testing.T) {
	keys := newTestKeySet(t)
	edBlob := edPublicKeyBlob(t, keys.edPublic, testApplication)
	ecBlob := ecPublicKeyBlob(t, keys.ecPublic, testApplication)
	edFrame := signEdFrame(t, keys.edPrivate, testApplication, []byte(testMessage), FlagUP, 1)
	ecFrame := signECFrame(t, keys.ecPrivate, testApplication, []byte(testMessage), FlagUP, 1)

	t.Run("public key truncation", func(t *testing.T) {
		checkCuts := func(name string, valid []byte) {
			t.Helper()
			cuts := []int{0, 1, 2, 3, 4, 5, 10, len(valid) - 1, len(valid) - 7}
			for _, cut := range cuts {
				if cut < 0 {
					continue
				}
				if _, err := ParsePublicKey(valid[:cut]); err == nil {
					t.Fatalf("%s cut=%d: expected parse error", name, cut)
				}
			}
		}
		checkCuts("ed25519 pub", edBlob)
		checkCuts("ecdsa pub", ecBlob)
	})

	t.Run("public key trailing bytes", func(t *testing.T) {
		for _, valid := range [][]byte{edBlob, ecBlob} {
			_, err := ParsePublicKey(append(append([]byte(nil), valid...), 0x00))
			if !errors.Is(err, ErrTrailingBytes) {
				t.Fatalf("want ErrTrailingBytes, got %v", err)
			}
		}
	})

	t.Run("public key bad length prefix", func(t *testing.T) {
		bad := []byte{0x00, 0x00, 0x10, 0x00, 'x'} // declares 4096 bytes
		if _, err := ParsePublicKey(bad); !errors.Is(err, ErrTruncated) {
			t.Fatalf("want ErrTruncated, got %v", err)
		}
	})

	t.Run("public key unknown type", func(t *testing.T) {
		var buf bytes.Buffer
		writeSSHStringValue(&buf, "sk-rsa-sha2-256@openssh.com")
		if _, err := ParsePublicKey(buf.Bytes()); !errors.Is(err, ErrUnknownKeyType) {
			t.Fatalf("want ErrUnknownKeyType, got %v", err)
		}
	})

	t.Run("ed25519 wrong key size", func(t *testing.T) {
		var buf bytes.Buffer
		writeSSHStringValue(&buf, TypeSKEd25519)
		writeSSHString(&buf, bytes.Repeat([]byte{0x01}, 31))
		writeSSHStringValue(&buf, testApplication)
		if _, err := ParsePublicKey(buf.Bytes()); !errors.Is(err, ErrInvalidKey) {
			t.Fatalf("want ErrInvalidKey, got %v", err)
		}
	})

	t.Run("ecdsa wrong curve", func(t *testing.T) {
		var buf bytes.Buffer
		writeSSHStringValue(&buf, TypeSKECDSA)
		writeSSHStringValue(&buf, "nistp384")
		writeSSHString(&buf, p256UncompressedPoint(keys.ecPublic))
		writeSSHStringValue(&buf, testApplication)
		if _, err := ParsePublicKey(buf.Bytes()); !errors.Is(err, ErrInvalidKey) {
			t.Fatalf("want ErrInvalidKey, got %v", err)
		}
	})

	t.Run("ecdsa point wrong length", func(t *testing.T) {
		var buf bytes.Buffer
		writeSSHStringValue(&buf, TypeSKECDSA)
		writeSSHStringValue(&buf, CurveNISTP256)
		writeSSHString(&buf, bytes.Repeat([]byte{0x04}, 64))
		writeSSHStringValue(&buf, testApplication)
		if _, err := ParsePublicKey(buf.Bytes()); !errors.Is(err, ErrInvalidKey) {
			t.Fatalf("want ErrInvalidKey, got %v", err)
		}
	})

	t.Run("ecdsa point not on curve", func(t *testing.T) {
		point := make([]byte, p256PointSize)
		point[0] = 0x04
		var buf bytes.Buffer
		writeSSHStringValue(&buf, TypeSKECDSA)
		writeSSHStringValue(&buf, CurveNISTP256)
		writeSSHString(&buf, point)
		writeSSHStringValue(&buf, testApplication)
		if _, err := ParsePublicKey(buf.Bytes()); !errors.Is(err, ErrInvalidKey) {
			t.Fatalf("want ErrInvalidKey for off-curve point, got %v", err)
		}
	})

	t.Run("frame truncation", func(t *testing.T) {
		checkFrameCuts := func(name string, valid []byte) {
			t.Helper()
			for _, cut := range []int{0, 1, 4, 5, 20, len(valid) - 1, len(valid) - 6} {
				if cut < 0 {
					continue
				}
				if _, err := ParseSignatureFrame(valid[:cut]); err == nil {
					t.Fatalf("%s frame cut=%d: expected error", name, cut)
				}
			}
		}
		checkFrameCuts("ed25519", edFrame)
		checkFrameCuts("ecdsa", ecFrame)
	})

	t.Run("frame trailing bytes", func(t *testing.T) {
		for _, valid := range [][]byte{edFrame, ecFrame} {
			_, err := ParseSignatureFrame(append(append([]byte(nil), valid...), 0xff))
			if !errors.Is(err, ErrTrailingBytes) {
				t.Fatalf("want ErrTrailingBytes, got %v", err)
			}
		}
	})

	t.Run("frame unknown type", func(t *testing.T) {
		var buf bytes.Buffer
		writeSSHStringValue(&buf, "sk-mystery@openssh.com")
		writeSSHString(&buf, []byte("x"))
		buf.WriteByte(FlagUP)
		writeSSHUint32(&buf, 1)
		blob := buf.Bytes()
		if _, err := ParseSignatureFrame(blob); !errors.Is(err, ErrUnknownKeyType) {
			t.Fatalf("want ErrUnknownKeyType, got %v", err)
		}
	})

	t.Run("ed inner wrong length", func(t *testing.T) {
		pub := mustParse(t, edBlob)
		frame := &SignatureFrame{Type: TypeSKEd25519, InnerSignature: make([]byte, 63), Flags: FlagUP, Counter: 1}
		if err := VerifySignature(pub, frame, []byte(testMessage)); !errors.Is(err, ErrInvalidSignature) {
			t.Fatalf("want ErrInvalidSignature, got %v", err)
		}
	})

	t.Run("ecdsa inner bad algorithm", func(t *testing.T) {
		pub := mustParse(t, ecBlob)
		var inner bytes.Buffer
		writeSSHStringValue(&inner, "ssh-rsa")
		writeSSHString(&inner, []byte{1, 2, 3})
		frame := &SignatureFrame{Type: TypeSKECDSA, InnerSignature: inner.Bytes(), Flags: FlagUP, Counter: 1}
		if err := VerifySignature(pub, frame, []byte(testMessage)); !errors.Is(err, ErrInvalidSignature) {
			t.Fatalf("want ErrInvalidSignature, got %v", err)
		}
	})

	t.Run("ecdsa inner trailing bytes", func(t *testing.T) {
		pub := mustParse(t, ecBlob)
		frame := mustParseFrame(t, ecFrame)
		frame.InnerSignature = append(append([]byte(nil), frame.InnerSignature...), 0x00)
		if _, _, err := DecodeECDSAInner(frame.InnerSignature); !errors.Is(err, ErrTrailingBytes) {
			t.Fatalf("want ErrTrailingBytes, got %v", err)
		}
		if err := VerifySignature(pub, frame, []byte(testMessage)); !errors.Is(err, ErrTrailingBytes) {
			t.Fatalf("Verify want ErrTrailingBytes, got %v", err)
		}
	})

	t.Run("ecdsa inner truncated mpint", func(t *testing.T) {
		frame := &SignatureFrame{
			Type:           TypeSKECDSA,
			InnerSignature: []byte{0, 0, 0, 19, 'e', 'c', 'd', 's', 'a', '-', 's', 'h', 'a', '2', '-', 'n', 'i', 's', 't', 'p', '2', '5', '6', 0, 0, 0, 32, 1, 2},
			Flags:          FlagUP,
			Counter:        1,
		}
		if _, _, err := DecodeECDSAInner(frame.InnerSignature); !errors.Is(err, ErrTruncated) {
			t.Fatalf("want ErrTruncated, got %v", err)
		}
	})
}

func TestMarshalParseCanonicalRoundTrip(t *testing.T) {
	keys := newTestKeySet(t)

	edOriginal := edPublicKeyBlob(t, keys.edPublic, testApplication)
	edParsed := mustParse(t, edOriginal)
	edRewritten, err := edParsed.MarshalSSH()
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(edOriginal, edRewritten) {
		t.Fatal("ed public blob is not canonically reproducible")
	}

	ecOriginal := ecPublicKeyBlob(t, keys.ecPublic, testApplication)
	ecParsed := mustParse(t, ecOriginal)
	ecRewritten, err := ecParsed.MarshalSSH()
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(ecOriginal, ecRewritten) {
		t.Fatal("ec public blob is not canonically reproducible")
	}

	edFrameOriginal := signEdFrame(t, keys.edPrivate, testApplication, []byte(testMessage), 0x05, 99)
	edFrameParsed := mustParseFrame(t, edFrameOriginal)
	edFrameRewritten, err := edFrameParsed.MarshalSSH()
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(edFrameOriginal, edFrameRewritten) {
		t.Fatal("ed frame is not canonically reproducible")
	}

	ecFrameOriginal := signECFrame(t, keys.ecPrivate, testApplication, []byte(testMessage), 0x01, 100)
	ecFrameParsed := mustParseFrame(t, ecFrameOriginal)
	ecFrameRewritten, err := ecFrameParsed.MarshalSSH()
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(ecFrameOriginal, ecFrameRewritten) {
		t.Fatal("ec frame is not canonically reproducible")
	}
}

func TestZeroValuePolicyUsesMemoryStoreAndFailsClosed(t *testing.T) {
	keys := newTestKeySet(t)
	pubBlob := edPublicKeyBlob(t, keys.edPublic, testApplication)
	frameBlob := signEdFrame(t, keys.edPrivate, testApplication, []byte(testMessage), FlagUP, 1)

	policy := &Policy{AllowedApplications: []string{testApplication}}
	if _, err := policy.VerifyBlobs(pubBlob, frameBlob, []byte(testMessage)); err != nil {
		t.Fatalf("zero-value policy with whitelist should work: %v", err)
	}

	var nilPolicy *Policy
	if _, err := nilPolicy.VerifyBlobs(pubBlob, frameBlob, []byte(testMessage)); !errors.Is(err, ErrInvalidArgument) {
		t.Fatalf("nil policy: want ErrInvalidArgument, got %v", err)
	}
}

func TestMemoryCounterStoreConcurrent(t *testing.T) {
	store := NewMemoryCounterStore()
	var wg sync.WaitGroup
	for i := 0; i < 64; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			keyID := fmt.Sprintf("key-%d", i%8)
			_ = store.Set(keyID, uint32(i))
			_, _, _ = store.Get(keyID)
		}(i)
	}
	wg.Wait()
	if len(store.Snapshot()) != 8 {
		t.Fatalf("snapshot size = %d, want 8", len(store.Snapshot()))
	}
}

func mustParse(t *testing.T, blob []byte) *PublicKey {
	t.Helper()
	key, err := ParsePublicKey(blob)
	if err != nil {
		t.Fatalf("ParsePublicKey: %v", err)
	}
	return key
}

func mustParseFrame(t *testing.T, blob []byte) *SignatureFrame {
	t.Helper()
	frame, err := ParseSignatureFrame(blob)
	if err != nil {
		t.Fatalf("ParseSignatureFrame: %v", err)
	}
	return frame
}
