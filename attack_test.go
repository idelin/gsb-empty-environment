package bgpsec

import (
	"crypto/ecdsa"
	"crypto/rand"
	"crypto/sha256"
	"testing"
)

// validThreeHop builds a signed three-hop IPv4 update and returns its raw
// bytes plus the per-hop keys and parsed update.
func validThreeHop(t *testing.T) ([]byte, *Update, MemoryKeyStore, []*ecdsa.PrivateKey, Prefix) {
	t.Helper()
	k0, _ := GenerateP256Key()
	k1, _ := GenerateP256Key()
	k2, _ := GenerateP256Key()
	keys := keyStoreFor(t, k0, k1, k2)
	prefix := mustParseCIDR(t, "192.0.2.0/24")
	raw, err := BuildBGPsecUpdate(BuildConfig{
		LocalASN: 65000,
		Prefix:   prefix,
		Chain: []ChainHop{
			{ASN: 64500, Key: k0},
			{ASN: 65536, Key: k1},
			{ASN: 64496, Key: k2},
		},
	})
	if err != nil {
		t.Fatalf("build: %v", err)
	}
	u, err := ParseUpdate(raw)
	if err != nil {
		t.Fatalf("parse: %v", err)
	}
	return raw, u, keys, []*ecdsa.PrivateKey{k0, k1, k2}, prefix
}

func baseOpts(keys KeyStore) Options {
	return Options{LocalASN: 65000, PeerASN: 64500, Keys: keys}
}

// TestMiddleASStrippingIntercepted simulates an intermediate AS removing its
// own Secure_Path segment and Signature_Segment (AS-Stripping / path
// shortening). The remaining signatures no longer cover the shortened path,
// so verification must fail.
func TestMiddleASStrippingIntercepted(t *testing.T) {
	_, u, keys, _, prefix := validThreeHop(t)

	bp := u.BGPsec
	// Drop wire index 1 (AS 65536, the middle hop) and its signature.
	strippedSegs := []SecureSegment{bp.Segments[0], bp.Segments[2]}
	strippedSigs := []SignatureSegment{bp.Blocks[0].Segments[0], bp.Blocks[0].Segments[2]}
	stripped := &BGPsecPath{
		Segments: strippedSegs,
		Blocks:   []SignatureBlock{{AlgoID: AlgoSuiteECDSAP256SHA256, Segments: strippedSigs}},
	}

	attrs := EncodePathAttr(AttrFlagTransitive, AttrTypeOrigin, []byte{0x00})
	attrs = append(attrs, EncodePathAttr(AttrFlagOptional, AttrTypeBGPsecPath, stripped.Encode())...)
	rawStripped := BuildUpdateMessage(nil, attrs, prefix.Encoding())

	report, err := VerifyRaw(rawStripped, baseOpts(keys))
	requireCode(t, err, CodeBadSignature)
	if report != nil && report.Accepted {
		t.Fatalf("stripped route was accepted")
	}
}

// TestStripSegmentKeepsSignaturesCountMismatch removes a Secure_Path segment
// but leaves all Signature_Segments in place; the count invariant must reject.
func TestStripSegmentKeepsSignaturesCountMismatch(t *testing.T) {
	_, u, _, _, _ := validThreeHop(t)
	bp := u.BGPsec
	short := &BGPsecPath{
		Segments: []SecureSegment{bp.Segments[0], bp.Segments[2]},
		Blocks:   bp.Blocks, // still 3 signature segments
	}
	attrs := EncodePathAttr(AttrFlagTransitive, AttrTypeOrigin, []byte{0x00})
	attrs = append(attrs, EncodePathAttr(AttrFlagOptional, AttrTypeBGPsecPath, short.Encode())...)
	raw := BuildUpdateMessage(nil, attrs, mustParseCIDR(t, "192.0.2.0/24").Encoding())

	_, err := ParseUpdate(raw)
	requireCode(t, err, CodeCountMismatch)
}

// TestMixedASPathAndBGPsecRejected builds an UPDATE containing both the
// traditional AS_PATH attribute (type 2) and BGPsec_Path (type 33).
func TestMixedASPathAndBGPsecRejected(t *testing.T) {
	raw, _, keys, _, prefix := validThreeHop(t)
	u, err := ParseUpdate(raw)
	if err != nil {
		t.Fatal(err)
	}
	asPathAttr := EncodePathAttr(AttrFlagTransitive, AttrTypeASPath, EncodeASPathValue([]uint32{64500, 64496}, 2))
	bgpsecAttr := EncodePathAttr(AttrFlagOptional, AttrTypeBGPsecPath, u.BGPsec.Raw)
	originAttr := EncodePathAttr(AttrFlagTransitive, AttrTypeOrigin, []byte{0x00})
	mixed := BuildUpdateMessage(nil, append(append(originAttr, asPathAttr...), bgpsecAttr...), prefix.Encoding())

	// Parser must still expose both attributes.
	mu, perr := ParseUpdate(mixed)
	if perr != nil {
		t.Fatalf("mixed frame should parse: %v", perr)
	}
	if !mu.HasASPath || !mu.HasBGPsec {
		t.Fatalf("expected both AS_PATH and BGPsec_Path decoded")
	}
	_, err = Verify(mu, baseOpts(keys))
	requireCode(t, err, CodeMixedPath)
}

// TestDowngradeStrippedBGPsecPeer detects a known BGPsec peer sending an
// unsigned legacy AS_PATH route in strict mode.
func TestDowngradeStrippedBGPsecPeer(t *testing.T) {
	prefix := mustParseCIDR(t, "192.0.2.0/24")
	plain, err := BuildPlainUpdate(PlainUpdateConfig{
		Prefix: prefix,
		ASNs:   []uint32{64496},
	})
	if err != nil {
		t.Fatal(err)
	}
	opts := Options{
		LocalASN:         65000,
		PeerASN:          64500,
		Strict:           true,
		ROAs:             NewROATable(),
		KnownBGPSECPeers: map[uint32]bool{64500: true},
	}
	opts.ROAs.AddROA(64496, "192.0.2.0/24", 24)

	_, err = VerifyRaw(plain, opts)
	requireCode(t, err, CodeDowngrade)

	// Non-strict mode: the same unsigned route is processed normally (ROA Valid).
	opts.Strict = false
	r, err := VerifyRaw(plain, opts)
	if err != nil {
		t.Fatalf("non-strict plain route should pass: %v", err)
	}
	if !r.Accepted || r.ROA.State != ROAValid {
		t.Fatalf("plain route report accepted=%v roa=%s", r.Accepted, r.ROA.State)
	}

	// Strict mode but the peer is not a known BGPsec speaker: allowed.
	opts.Strict = true
	opts.KnownBGPSECPeers = map[uint32]bool{99999: true}
	if _, err := VerifyRaw(plain, opts); err != nil {
		t.Fatalf("unknown peer plain route should not trigger downgrade: %v", err)
	}
}

// TestZeroPCountUnauthorized checks the pCount=0 route-server abuse rule.
func TestZeroPCountUnauthorized(t *testing.T) {
	k0, _ := GenerateP256Key()
	k1, _ := GenerateP256Key()
	keys := keyStoreFor(t, k0, k1)
	prefix := mustParseCIDR(t, "192.0.2.0/24")
	// Explicit pCount=0 on the newest segment (route-server style), signed
	// over the exact zero-pCount segment encoding.
	segs := []SecureSegment{{PCount: 0, Flags: 0, ASN: 64500}, {PCount: 1, Flags: 0, ASN: 64496}}
	raw := buildChainRaw(t, 65000, prefix, segs, []*ecdsa.PrivateKey{k0, k1})

	_, err := VerifyRaw(raw, Options{LocalASN: 65000, Keys: keys})
	requireCode(t, err, CodeZeroPCount)

	// Authorized route-server AS passes the structural gate and verifies.
	r, err := VerifyRaw(raw, Options{
		LocalASN:              65000,
		Keys:                  keys,
		ZeroPCountAllowedASNs: map[uint32]bool{64500: true},
	})
	if err != nil {
		t.Fatalf("authorized pCount=0 hop should verify: %v", err)
	}
	if !r.Accepted {
		t.Fatalf("report not accepted: code=%s", r.Code)
	}
}

// TestConfederationFlagBoundary checks Confed_Segment handling.
func TestConfederationFlagBoundary(t *testing.T) {
	k0, _ := GenerateP256Key()
	k1, _ := GenerateP256Key()
	keys := keyStoreFor(t, k0, k1)
	prefix := mustParseCIDR(t, "192.0.2.0/24")
	raw, err := BuildBGPsecUpdate(BuildConfig{
		LocalASN: 65000,
		Prefix:   prefix,
		Chain: []ChainHop{
			{ASN: 64500, Flags: SegFlagConfedSegment, Key: k0},
			{ASN: 64496, Flags: SegFlagConfedSegment, Key: k1},
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	_, err = VerifyRaw(raw, Options{LocalASN: 65000, Keys: keys})
	requireCode(t, err, CodeConfedFlag)

	r, err := VerifyRaw(raw, Options{LocalASN: 65000, Keys: keys, PeerInConfederation: true})
	if err != nil {
		t.Fatalf("confed-internal path should verify: %v", err)
	}
	if !r.Accepted {
		t.Fatalf("confed path rejected: code=%s reason=%s", r.Code, r.Reason)
	}

	// Undefined flag bits are a strict structural violation.
	bad := &BGPsecPath{
		Segments: []SecureSegment{{PCount: 1, Flags: 0x01, ASN: 64500}},
		Blocks: []SignatureBlock{{AlgoID: 1, Segments: []SignatureSegment{
			{SKI: [20]byte{}, Signature: []byte("x")},
		}}},
	}
	attrs := EncodePathAttr(AttrFlagTransitive, AttrTypeOrigin, []byte{0})
	attrs = append(attrs, EncodePathAttr(AttrFlagOptional, AttrTypeBGPsecPath, bad.Encode())...)
	rawBad := BuildUpdateMessage(nil, attrs, prefix.Encoding())
	_, err = VerifyRaw(rawBad, Options{LocalASN: 65000, Keys: keys})
	requireCode(t, err, CodeInvalidFlags)
}

// TestASLoopDetection covers both local-AS-in-path and repeated ASN segments.
func TestASLoopDetection(t *testing.T) {
	k0, _ := GenerateP256Key()
	k1, _ := GenerateP256Key()
	k2, _ := GenerateP256Key()
	keys := keyStoreFor(t, k0, k1, k2)
	prefix := mustParseCIDR(t, "10.0.0.0/24")

	// Path already contains the receiving AS 65000 -> loop.
	rawLocal, err := BuildBGPsecUpdate(BuildConfig{
		LocalASN: 65000,
		Prefix:   prefix,
		Chain: []ChainHop{
			{ASN: 64500, Key: k0},
			{ASN: 65000, Key: k1},
			{ASN: 64496, Key: k2},
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	_, err = VerifyRaw(rawLocal, Options{LocalASN: 65000, Keys: keys})
	requireCode(t, err, CodeASLoop)

	// Repeated transit ASN at two distinct segment positions.
	k3, _ := GenerateP256Key()
	keys2 := keyStoreFor(t, k0, k1, k3, k2)
	rawDup, err := BuildBGPsecUpdate(BuildConfig{
		LocalASN: 65000,
		Prefix:   prefix,
		Chain: []ChainHop{
			{ASN: 64500, Key: k0},
			{ASN: 65536, Key: k1},
			{ASN: 65536, Key: k3},
			{ASN: 64496, Key: k2},
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	_, err = VerifyRaw(rawDup, Options{LocalASN: 65000, Keys: keys2})
	requireCode(t, err, CodeASLoop)
}

// TestSignatureByteTamper flips a byte inside the trailing DER signature and
// expects a cryptographic failure.
func TestSignatureByteTamper(t *testing.T) {
	raw, _, keys, _, _ := validThreeHop(t)
	tampered := append([]byte(nil), raw...)
	tampered[len(tampered)-1] ^= 0xFF // last octet is the final signature byte
	_, err := VerifyRaw(tampered, baseOpts(keys))
	requireCode(t, err, CodeBadSignature)
}

// TestNLRIByteTamper changes the announced prefix after signing; every hop
// signature must break because the NLRI is covered by to_be_signed.
func TestNLRIByteTamper(t *testing.T) {
	raw, _, keys, _, _ := validThreeHop(t)
	tampered := append([]byte(nil), raw...)
	// Legacy IPv4 NLRI is the trailing 4 bytes: 18 C0 00 02; flip last byte.
	tampered[len(tampered)-1] = 0x03
	_, err := VerifyRaw(tampered, baseOpts(keys))
	requireCode(t, err, CodeBadSignature)
}

// TestUnknownSKIRejected uses a key store that does not contain the signer SKI.
func TestUnknownSKIRejected(t *testing.T) {
	raw, _, _, _, _ := validThreeHop(t)
	other, _ := GenerateP256Key()
	ks := keyStoreFor(t, other) // none of the chain keys
	_, err := VerifyRaw(raw, Options{LocalASN: 65000, Keys: ks})
	requireCode(t, err, CodeNoKey)
}

// TestTwoSignatureBlocks verifies parsing and verification of two blocks
// (algorithm-transition style) carried in one attribute value.
func TestTwoSignatureBlocks(t *testing.T) {
	k0, _ := GenerateP256Key()
	k1, _ := GenerateP256Key()
	keys := keyStoreFor(t, k0, k1)
	prefix := mustParseCIDR(t, "192.0.2.0/24")

	segments := []SecureSegment{{PCount: 1, ASN: 64500}, {PCount: 1, ASN: 64496}}
	sign := func(i int, key *ecdsa.PrivateKey) SignatureSegment {
		target := uint32(65000)
		if i > 0 {
			target = segments[i-1].ASN
		}
		tbs := BuildToBeSigned(target, segments[i:], AlgoSuiteECDSAP256SHA256, prefix)
		d := sha256.Sum256(tbs)
		der, err := ecdsa.SignASN1(rand.Reader, key, d[:])
		if err != nil {
			t.Fatal(err)
		}
		ski, _ := SKIFromPublicKey(&key.PublicKey)
		return SignatureSegment{SKI: ski, Signature: der}
	}
	block := SignatureBlock{AlgoID: 1, Segments: []SignatureSegment{sign(0, k0), sign(1, k1)}}
	bp := &BGPsecPath{Segments: segments, Blocks: []SignatureBlock{block, block}}
	attrs := EncodePathAttr(AttrFlagTransitive, AttrTypeOrigin, []byte{0})
	attrs = append(attrs, EncodePathAttr(AttrFlagOptional, AttrTypeBGPsecPath, bp.Encode())...)
	raw := BuildUpdateMessage(nil, attrs, prefix.Encoding())

	r, err := VerifyRaw(raw, Options{LocalASN: 65000, Keys: keys})
	if err != nil {
		t.Fatalf("two-block verification failed: %v", err)
	}
	if !r.Accepted || len(r.Hops) != 4 { // 2 blocks x 2 hops
		t.Fatalf("accepted=%v hops=%d", r.Accepted, len(r.Hops))
	}
}

// buildChainRaw signs the supplied wire segments verbatim (so tests can craft
// pCount=0 or unusual flag combinations) with one key per segment and wraps
// them in a complete BGPsec UPDATE.
func buildChainRaw(t *testing.T, localASN uint32, prefix Prefix, segs []SecureSegment, keys []*ecdsa.PrivateKey) []byte {
	t.Helper()
	if len(segs) != len(keys) {
		t.Fatalf("buildChainRaw: %d segments vs %d keys", len(segs), len(keys))
	}
	sigs := make([]SignatureSegment, len(segs))
	for i := range segs {
		target := localASN
		if i > 0 {
			target = segs[i-1].ASN
		}
		tbs := BuildToBeSigned(target, segs[i:], AlgoSuiteECDSAP256SHA256, prefix)
		digest := sha256.Sum256(tbs)
		derSig, err := ecdsa.SignASN1(rand.Reader, keys[i], digest[:])
		if err != nil {
			t.Fatal(err)
		}
		ski, err := SKIFromPublicKey(&keys[i].PublicKey)
		if err != nil {
			t.Fatal(err)
		}
		sigs[i] = SignatureSegment{SKI: ski, Signature: derSig}
	}
	bp := &BGPsecPath{Segments: segs, Blocks: []SignatureBlock{{AlgoID: AlgoSuiteECDSAP256SHA256, Segments: sigs}}}
	attrs := EncodePathAttr(AttrFlagTransitive, AttrTypeOrigin, []byte{0x00})
	attrs = append(attrs, EncodePathAttr(AttrFlagOptional, AttrTypeBGPsecPath, bp.Encode())...)
	return BuildUpdateMessage(nil, attrs, prefix.Encoding())
}
