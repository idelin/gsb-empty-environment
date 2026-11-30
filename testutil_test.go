package openpgp

import (
	"bytes"
	"crypto/ed25519"
	"crypto/sha1"
	"crypto/sha256"
	"crypto/sha512"
	"encoding/binary"
	"hash"
	"testing"
	"time"
)

var (
	testKeyTime  = time.Date(2024, 1, 1, 0, 0, 0, 0, time.UTC)
	testCertTime = time.Date(2024, 1, 2, 0, 0, 0, 0, time.UTC)
	testSigTime  = time.Date(2024, 1, 3, 0, 0, 0, 0, time.UTC)
	testNow      = time.Date(2024, 1, 4, 0, 0, 0, 0, time.UTC)
)

type testKey struct {
	private ed25519.PrivateKey
	public  ed25519.PublicKey
	body    []byte
	alg     uint8
}

func makeTestKey(t testing.TB, seed byte, created time.Time, alg uint8) *testKey {
	t.Helper()
	seedBytes := bytes.Repeat([]byte{seed}, ed25519.SeedSize)
	private := ed25519.NewKeyFromSeed(seedBytes)
	public := private.Public().(ed25519.PublicKey)

	body := []byte{4}
	body = appendUint32(body, uint32(created.Unix()))
	body = append(body, alg)
	switch alg {
	case PubKeyAlgoEd25519:
		body = append(body, public...)
	case PubKeyAlgoEdDSA:
		body = append(body, byte(len(ed25519CurveOID)))
		body = append(body, ed25519CurveOID...)
		body = append(body, makeMPI(append([]byte{0x40}, public...))...)
	default:
		t.Fatalf("unsupported test key algorithm %d", alg)
	}
	return &testKey{private: private, public: public, body: body, alg: alg}
}

func (k *testKey) fingerprint() []byte {
	sum := sha1.Sum(k.body)
	return sum[:]
}

func (k *testKey) keyID() uint64 {
	fp := k.fingerprint()
	return binary.BigEndian.Uint64(fp[len(fp)-8:])
}

type signatureOptions struct {
	sigType      uint8
	hashAlg      uint8
	omitCreation bool
	omitIssuer   bool
	unhashed     []byte
	hashedExtra  []byte
	publicKeyAlg uint8
}

func makeDataSignature(t testing.TB, key *testKey, signedData []byte, created time.Time, opts signatureOptions) []byte {
	t.Helper()
	if opts.sigType == 0 {
		opts.sigType = SigTypeBinary
	}
	if opts.hashAlg == 0 {
		opts.hashAlg = HashAlgoSHA256
	}
	if opts.publicKeyAlg == 0 {
		opts.publicKeyAlg = key.alg
	}

	var hashed []byte
	if !opts.omitCreation {
		hashed = append(hashed, makeSubpacket(SubpacketSigCreationTime, false, uint32ToBytes(uint32(created.Unix())))...)
	}
	if !opts.omitIssuer {
		hashed = append(hashed, makeSubpacket(SubpacketIssuerFingerprint, false, append([]byte{4}, key.fingerprint()...))...)
	}
	hashed = append(hashed, opts.hashedExtra...)

	return makeSignatureBody(t, key, opts.sigType, opts.publicKeyAlg, opts.hashAlg, hashed, opts.unhashed, signedData)
}

func makeSignatureBody(t testing.TB, key *testKey, sigType, pubAlg, hashAlg uint8, hashed, unhashed, signedData []byte) []byte {
	t.Helper()
	digest := manualSignatureDigest(t, sigType, pubAlg, hashAlg, hashed, signedData)
	signature := ed25519.Sign(key.private, digest)

	body := []byte{4, sigType, pubAlg, hashAlg}
	body = appendUint16(body, uint16(len(hashed)))
	body = append(body, hashed...)
	body = appendUint16(body, uint16(len(unhashed)))
	body = append(body, unhashed...)
	body = append(body, digest[:2]...)
	if pubAlg == PubKeyAlgoEd25519 {
		body = append(body, signature...)
	} else {
		body = append(body, makeMPI(signature[:32])...)
		body = append(body, makeMPI(signature[32:])...)
	}
	return body
}

func manualSignatureDigest(t testing.TB, sigType, pubAlg, hashAlg uint8, hashed, signedData []byte) []byte {
	t.Helper()
	var h hash.Hash
	switch hashAlg {
	case HashAlgoSHA256:
		h = sha256.New()
	case HashAlgoSHA512:
		h = sha512.New()
	default:
		t.Fatalf("unsupported test hash algorithm %d", hashAlg)
	}
	h.Write(signedData)
	h.Write([]byte{4, sigType, pubAlg, hashAlg})
	h.Write(uint16ToBytes(uint16(len(hashed))))
	h.Write(hashed)
	h.Write([]byte{4})
	h.Write(uint32ToBytes(uint32(len(hashed))))
	return h.Sum(nil)
}

func makeMPI(value []byte) []byte {
	bits := len(value) * 8
	data := bytes.TrimLeft(value, "\x00")
	if len(data) > 0 {
		bits = len(data)*8 - leadingZeroBits(data[0])
	} else {
		bits = 0
	}
	out := uint16ToBytes(uint16(bits))
	return append(out, data...)
}

func leadingZeroBits(b byte) int {
	n := 0
	for mask := byte(0x80); mask != 0 && b&mask == 0; mask >>= 1 {
		n++
	}
	return n
}

func makeSubpacket(typ uint8, critical bool, payload []byte) []byte {
	length := len(payload) + 1
	header := encodeSubpacketLength(length)
	typeOctet := typ
	if critical {
		typeOctet |= 0x80
	}
	return append(append(header, typeOctet), payload...)
}

func encodeSubpacketLength(length int) []byte {
	switch {
	case length < 192:
		return []byte{byte(length)}
	case length <= 16255:
		n := length - 192
		return []byte{byte(192 + n/256), byte(n % 256)}
	default:
		out := []byte{255}
		return appendUint32(out, uint32(length))
	}
}

func newPacket(tag PacketTag, body []byte) []byte {
	header := []byte{byte(0xc0 | uint8(tag))}
	header = append(header, encodePacketLength(len(body))...)
	return append(header, body...)
}

func encodePacketLength(length int) []byte {
	switch {
	case length < 192:
		return []byte{byte(length)}
	case length <= 8383:
		n := length - 192
		return []byte{byte(192 + n/256), byte(n % 256)}
	default:
		out := []byte{255}
		return appendUint32(out, uint32(length))
	}
}

type certificateOptions struct {
	uid                  string
	includeUID           bool
	primaryFlags         *uint8
	primaryExpiration    *uint32
	bindingFlags         *uint8
	bindingExpiration    *uint32
	includeCross         bool
	separateCross        bool
	badCross             bool
	unhashedBindingFlags *uint8
	subkeyRevoked        bool
	primaryRevoked       bool
	revocationTime       time.Time
	certTime             time.Time
}

func defaultCertificateOptions() certificateOptions {
	flags := uint8(KeyFlagSign)
	return certificateOptions{
		uid:            "Alice <alice@example.com>",
		includeUID:     true,
		bindingFlags:   &flags,
		includeCross:   true,
		revocationTime: testSigTime,
		certTime:       testCertTime,
	}
}

func makeTestCertificate(t testing.TB, primary, sub *testKey, opts certificateOptions) []byte {
	t.Helper()
	if opts.certTime.IsZero() {
		opts.certTime = testCertTime
	}
	if opts.revocationTime.IsZero() {
		opts.revocationTime = opts.certTime.Add(time.Hour)
	}

	var out []byte
	out = append(out, newPacket(TagPublicKey, primary.body)...)

	uid := []byte(opts.uid)
	if opts.includeUID {
		out = append(out, newPacket(TagUserID, uid)...)
		var hashed []byte
		hashed = append(hashed, makeSubpacket(SubpacketSigCreationTime, false, uint32ToBytes(uint32(opts.certTime.Unix())))...)
		hashed = append(hashed, makeSubpacket(SubpacketIssuerFingerprint, false, append([]byte{4}, primary.fingerprint()...))...)
		if opts.primaryFlags != nil {
			hashed = append(hashed, makeSubpacket(SubpacketKeyFlags, false, []byte{*opts.primaryFlags})...)
		}
		if opts.primaryExpiration != nil {
			hashed = append(hashed, makeSubpacket(SubpacketKeyExpirationTime, false, uint32ToBytes(*opts.primaryExpiration))...)
		}
		selfData := append(cloneBytes(primary.body), uid...)
		selfSig := makeSignatureBody(t, primary, SigTypePositiveCert, primary.alg, HashAlgoSHA256, hashed, nil, selfData)
		out = append(out, newPacket(TagSignature, selfSig)...)
	}

	out = append(out, newPacket(TagPublicSubkey, sub.body)...)
	bindingData := append(cloneBytes(primary.body), sub.body...)

	var crossBody []byte
	if opts.includeCross {
		var crossHashed []byte
		crossHashed = append(crossHashed, makeSubpacket(SubpacketSigCreationTime, false, uint32ToBytes(uint32(opts.certTime.Unix())))...)
		crossHashed = append(crossHashed, makeSubpacket(SubpacketIssuerFingerprint, false, append([]byte{4}, sub.fingerprint()...))...)
		if opts.badCross {
			crossBody = makeSignatureBody(t, primary, SigTypePrimaryBinding, primary.alg, HashAlgoSHA256, crossHashed, nil, bindingData)
		} else {
			crossBody = makeSignatureBody(t, sub, SigTypePrimaryBinding, sub.alg, HashAlgoSHA256, crossHashed, nil, bindingData)
		}
	}

	var bindingHashed []byte
	bindingHashed = append(bindingHashed, makeSubpacket(SubpacketSigCreationTime, false, uint32ToBytes(uint32(opts.certTime.Unix())))...)
	bindingHashed = append(bindingHashed, makeSubpacket(SubpacketIssuerFingerprint, false, append([]byte{4}, primary.fingerprint()...))...)
	if opts.bindingFlags != nil {
		bindingHashed = append(bindingHashed, makeSubpacket(SubpacketKeyFlags, false, []byte{*opts.bindingFlags})...)
	}
	if opts.bindingExpiration != nil {
		bindingHashed = append(bindingHashed, makeSubpacket(SubpacketKeyExpirationTime, false, uint32ToBytes(*opts.bindingExpiration))...)
	}
	if opts.includeCross && !opts.separateCross {
		bindingHashed = append(bindingHashed, makeSubpacket(SubpacketEmbeddedSignature, false, crossBody)...)
	}
	var bindingUnhashed []byte
	if opts.unhashedBindingFlags != nil {
		bindingUnhashed = makeSubpacket(SubpacketKeyFlags, false, []byte{*opts.unhashedBindingFlags})
	}
	binding := makeSignatureBody(t, primary, SigTypeSubkeyBinding, primary.alg, HashAlgoSHA256, bindingHashed, bindingUnhashed, bindingData)
	out = append(out, newPacket(TagSignature, binding)...)

	if opts.includeCross && opts.separateCross {
		out = append(out, newPacket(TagSignature, crossBody)...)
	}
	if opts.subkeyRevoked {
		var hashed []byte
		hashed = append(hashed, makeSubpacket(SubpacketSigCreationTime, false, uint32ToBytes(uint32(opts.revocationTime.Unix())))...)
		hashed = append(hashed, makeSubpacket(SubpacketIssuerFingerprint, false, append([]byte{4}, primary.fingerprint()...))...)
		hashed = append(hashed, makeSubpacket(SubpacketRevocationReason, false, []byte{1})...)
		revocation := makeSignatureBody(t, primary, SigTypeSubkeyRevocation, primary.alg, HashAlgoSHA256, hashed, nil, bindingData)
		out = append(out, newPacket(TagSignature, revocation)...)
	}
	if opts.primaryRevoked {
		var hashed []byte
		hashed = append(hashed, makeSubpacket(SubpacketSigCreationTime, false, uint32ToBytes(uint32(opts.revocationTime.Unix())))...)
		hashed = append(hashed, makeSubpacket(SubpacketIssuerFingerprint, false, append([]byte{4}, primary.fingerprint()...))...)
		hashed = append(hashed, makeSubpacket(SubpacketRevocationReason, false, []byte{2})...)
		revocation := makeSignatureBody(t, primary, SigTypeKeyRevocation, primary.alg, HashAlgoSHA256, hashed, nil, primary.body)
		out = append(out, newPacket(TagSignature, revocation)...)
	}
	return out
}

func makeLiteralPacket(content []byte) []byte {
	body := []byte{'b', byte(len("artifact.bin"))}
	body = append(body, []byte("artifact.bin")...)
	body = appendUint32(body, uint32(testSigTime.Unix()))
	body = append(body, content...)
	return newPacket(TagLiteralData, body)
}

func appendUint16(dst []byte, value uint16) []byte {
	var b [2]byte
	binary.BigEndian.PutUint16(b[:], value)
	return append(dst, b[:]...)
}

func appendUint32(dst []byte, value uint32) []byte {
	var b [4]byte
	binary.BigEndian.PutUint32(b[:], value)
	return append(dst, b[:]...)
}

func uint16ToBytes(value uint16) []byte {
	var b [2]byte
	binary.BigEndian.PutUint16(b[:], value)
	return b[:]
}

func uint32ToBytes(value uint32) []byte {
	var b [4]byte
	binary.BigEndian.PutUint32(b[:], value)
	return b[:]
}
