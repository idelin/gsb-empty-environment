package dnssec

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/sha256"
	"errors"
	"testing"
	"time"
)

type testZone struct {
	zone      []byte
	ksk       *ecdsa.PrivateKey
	zsk       ed25519.PrivateKey
	kskKey    *DNSKEY
	zskKey    *DNSKEY
	kskRaw    testRRWire
	zskRaw    testRRWire
	dnskeySig testRRWire
	anchor    DSAnchor
	verifier  *Verifier
	now       time.Time
}

func newTestZone(t *testing.T) *testZone {
	t.Helper()
	now := testNow()
	zone := mustEncodeTest(t, "example.")

	ksk := newECDSAKey(t, AlgECDSAP256SHA256)
	kskPublic := ecdsaPublicKeyWire(&ksk.PublicKey, 32)
	kskRData := append([]byte{0x01, 0x01, 0x03, AlgECDSAP256SHA256}, kskPublic...)
	kskKey, err := ParseDNSKEY(&RR{Type: TypeDNSKEY, RData: kskRData})
	if err != nil {
		t.Fatalf("ParseDNSKEY KSK: %v", err)
	}

	zskPrivate := newEd25519Key(t)
	zskPublic := []byte(zskPrivate.Public().(ed25519.PublicKey))
	zskRData := append([]byte{0x01, 0x00, 0x03, AlgED25519}, zskPublic...)
	zskKey, err := ParseDNSKEY(&RR{Type: TypeDNSKEY, RData: zskRData})
	if err != nil {
		t.Fatalf("ParseDNSKEY ZSK: %v", err)
	}

	dsDigest := sha256.Sum256(kskRData)
	anchor := DSAnchor{
		Owner: zone,
		DS: DS{
			KeyTag:     kskKey.KeyTag,
			Algorithm:  AlgECDSAP256SHA256,
			DigestType: DigestSHA256,
			Digest:     dsDigest[:],
		},
	}

	kskRR := &RR{NameWire: zone, Type: TypeDNSKEY, Class: ClassIN, TTL: 3600, RData: kskRData}
	zskRR := &RR{NameWire: zone, Type: TypeDNSKEY, Class: ClassIN, TTL: 3600, RData: zskRData}
	dnskeySignature := signTestRRSIG(t, zone, TypeDNSKEY, 3600, 1, AlgECDSAP256SHA256,
		kskKey.KeyTag, zone, []*RR{kskRR, zskRR}, func(input []byte) []byte {
			return signECDSAInput(t, ksk, input, 32)
		})
	dnskeySignatureWire := appendRRSIGRData(nil, dnskeySignature, zone)

	return &testZone{
		zone:      zone,
		ksk:       ksk,
		zsk:       zskPrivate,
		kskKey:    kskKey,
		zskKey:    zskKey,
		kskRaw:    testRRWire{Name: zone, Type: TypeDNSKEY, Class: ClassIN, TTL: 3600, RData: kskRData},
		zskRaw:    testRRWire{Name: zone, Type: TypeDNSKEY, Class: ClassIN, TTL: 3600, RData: zskRData},
		dnskeySig: testRRWire{Name: zone, Type: TypeRRSIG, Class: ClassIN, TTL: 3600, RData: dnskeySignatureWire},
		anchor:    anchor,
		verifier:  NewVerifier(anchor).WithNow(now),
		now:       now,
	}
}

func (z *testZone) dnskeyAuthority() []testRRWire {
	return []testRRWire{z.kskRaw, z.zskRaw, z.dnskeySig}
}

func signTestRRSIG(t *testing.T, owner []byte, covered uint16, ttl uint32, labels uint8,
	algorithm uint8, keyTag uint16, signer []byte, rrset []*RR, sign func([]byte) []byte) *RRSIG {
	t.Helper()
	inception, expiration := testValidityTimes()
	signature := &RRSIG{
		TypeCovered: covered,
		Algorithm:   algorithm,
		Labels:      labels,
		OriginalTTL: ttl,
		Expiration:  expiration,
		Inception:   inception,
		KeyTag:      keyTag,
		SignerWire:  append([]byte(nil), signer...),
	}
	rrsigRR := &RR{NameWire: owner, Class: ClassIN}
	input, _, _, err := BuildSignatureInput(nil, rrsigRR, signature, rrset)
	if err != nil {
		t.Fatalf("BuildSignatureInput(%d): %v", covered, err)
	}
	signature.Signature = sign(input)
	return signature
}

func buildPositiveResponse(t *testing.T, z *testZone) []byte {
	t.Helper()
	www := mustEncodeTest(t, "www.example.")
	a1 := &RR{NameWire: www, Type: TypeA, Class: ClassIN, TTL: 300, RData: []byte{192, 0, 2, 1}}
	a2 := &RR{NameWire: www, Type: TypeA, Class: ClassIN, TTL: 300, RData: []byte{192, 0, 2, 2}}
	aSignature := signTestRRSIG(t, www, TypeA, 300, 2, AlgED25519, z.zskKey.KeyTag, z.zone,
		[]*RR{a1, a2}, func(input []byte) []byte { return ed25519.Sign(z.zsk, input) })
	aSignatureWire := appendRRSIGRData(nil, aSignature, z.zone)

	answer := []testRRWire{
		{Name: www, Type: TypeA, Class: ClassIN, TTL: 300, RData: []byte{192, 0, 2, 1}},
		{Name: www, Type: TypeA, Class: ClassIN, TTL: 300, RData: []byte{192, 0, 2, 2}},
		{Name: www, Type: TypeRRSIG, Class: ClassIN, TTL: 300, RData: aSignatureWire},
	}
	questions := []testQuestionWire{{Name: www, Type: TypeA, Class: ClassIN}}
	return buildTestMessage(0x4242, 0x8180, questions, answer, z.dnskeyAuthority(), nil)
}

func TestVerifierPositiveAnswerDSDNSKEYRRSIGChain(t *testing.T) {
	z := newTestZone(t)
	raw := buildPositiveResponse(t, z)

	report, err := z.verifier.VerifyRaw(raw, nil)
	if err != nil {
		t.Fatalf("VerifyRaw positive: %v", err)
	}
	if !report.Secure || len(report.AnswerRecords) != 2 {
		t.Fatalf("unexpected report: secure=%v answers=%d", report.Secure, len(report.AnswerRecords))
	}
	if len(report.Authenticated) != 2 {
		t.Fatalf("authenticated RRsets = %d, want A and DNSKEY", len(report.Authenticated))
	}

	message, err := ParseMessage(raw)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(message.Answer[0].RData, []byte{192, 0, 2, 1}) {
		t.Fatalf("unexpected first A RDATA: %x", message.Answer[0].RData)
	}
	message.Answer[0].RData[3] = 9
	_, err = z.verifier.VerifyMessage(message, nil)
	if !errors.Is(err, ErrVerification) || !errors.Is(err, ErrBadSignature) {
		t.Fatalf("tampered answer error = %v, want ErrVerification/ErrBadSignature", err)
	}

	noAnchor := NewVerifier().WithNow(z.now)
	if _, err := noAnchor.VerifyRaw(raw, nil); !errors.Is(err, ErrTrustAnchor) {
		t.Fatalf("missing anchor error = %v, want ErrTrustAnchor", err)
	}
}

func TestDSAnchorFromRRAndDSDigestMatch(t *testing.T) {
	z := newTestZone(t)
	dsRData := appendU16(nil, z.anchor.DS.KeyTag)
	dsRData = append(dsRData, z.anchor.DS.Algorithm, z.anchor.DS.DigestType)
	dsRData = append(dsRData, z.anchor.DS.Digest...)
	dsRR := &RR{NameWire: z.zone, Type: TypeDS, Class: ClassIN, TTL: 3600, RData: dsRData}

	parsedDS, err := ParseDS(dsRR)
	if err != nil {
		t.Fatalf("ParseDS: %v", err)
	}
	keyRR := &RR{Type: TypeDNSKEY, RData: z.kskRaw.RData}
	if !parsedDS.MatchesDNSKEY(z.kskKey, keyRR) {
		t.Fatal("DS digest does not match generated KSK DNSKEY RDATA")
	}

	anchor, err := DSAnchorFromRR(dsRR)
	if err != nil {
		t.Fatalf("DSAnchorFromRR: %v", err)
	}
	if !bytes.Equal(anchor.Owner, z.zone) || anchor.DS.KeyTag != z.anchor.DS.KeyTag {
		t.Fatalf("unexpected parsed anchor: %+v", anchor)
	}

	raw := buildPositiveResponse(t, z)
	verifier := NewVerifier(anchor).WithNow(z.now)
	if report, err := verifier.VerifyRaw(raw, nil); err != nil || !report.Secure {
		t.Fatalf("verification from parsed DS anchor failed: report=%+v err=%v", report, err)
	}
}

func buildNSEC3Response(t *testing.T, z *testZone, qname string, rcode uint16, ownerHash []byte, bitmapTypes ...uint16) (*Report, []byte, error) {
	t.Helper()
	qnameWire := mustEncodeTest(t, qname)
	bitmap := encodeTypeBitmap(bitmapTypes...)
	nsecOwner := nsec3OwnerWire(z.zone, ownerHash)
	nsecRData := nsec3RData(nil, ownerHash, 0, bitmap)
	nsecRR := &RR{NameWire: nsecOwner, Type: TypeNSEC3, Class: ClassIN, TTL: 3600, RData: nsecRData}
	nsecSignature := signTestRRSIG(t, nsecOwner, TypeNSEC3, 3600, 2, AlgED25519,
		z.zskKey.KeyTag, z.zone, []*RR{nsecRR}, func(input []byte) []byte {
			return ed25519.Sign(z.zsk, input)
		})
	nsecSignatureWire := appendRRSIGRData(nil, nsecSignature, z.zone)

	authority := append(z.dnskeyAuthority(),
		testRRWire{Name: nsecOwner, Type: TypeNSEC3, Class: ClassIN, TTL: 3600, RData: nsecRData},
		testRRWire{Name: nsecOwner, Type: TypeRRSIG, Class: ClassIN, TTL: 3600, RData: nsecSignatureWire},
	)
	flags := uint16(0x8180) | (rcode & 0x000f)
	raw := buildTestMessage(0x5151, flags,
		[]testQuestionWire{{Name: qnameWire, Type: TypeA, Class: ClassIN}},
		nil, authority, nil)
	report, err := z.verifier.VerifyRaw(raw, nil)
	return report, raw, err
}

func TestVerifierNXDOMAINNSEC3EndToEnd(t *testing.T) {
	z := newTestZone(t)
	closestEncloserHash := mustNSEC3Hash(t, z.zone, 0, nil)
	report, _, err := buildNSEC3Response(t, z, "missing.example.", 3, closestEncloserHash,
		TypeSOA, TypeNS, TypeDNSKEY, TypeRRSIG, TypeNSEC3PARAM)
	if err != nil {
		t.Fatalf("NXDOMAIN verification: %v", err)
	}
	if !report.Secure || report.NXDOMAINProof == nil {
		t.Fatalf("expected secure NXDOMAIN proof: %+v", report)
	}
	if !bytes.Equal(report.NXDOMAINProof.ClosestEncloser, z.zone) {
		t.Fatalf("closest encloser = %x", report.NXDOMAINProof.ClosestEncloser)
	}
	if !bytes.Equal(report.NXDOMAINProof.NextCloser, mustEncodeTest(t, "missing.example.")) {
		t.Fatalf("next closer = %x", report.NXDOMAINProof.NextCloser)
	}
	if !bytes.Equal(report.NXDOMAINProof.Wildcard, mustEncodeTest(t, "*.example.")) {
		t.Fatalf("wildcard = %x", report.NXDOMAINProof.Wildcard)
	}
	if len(report.NSEC3Records) != 1 {
		t.Fatalf("NSEC3 records = %d", len(report.NSEC3Records))
	}
}

func TestVerifierNODATANSEC3EndToEndAndForgery(t *testing.T) {
	z := newTestZone(t)
	qname := "nodata.example."
	qHash := mustNSEC3Hash(t, mustEncodeTest(t, qname), 0, nil)
	report, _, err := buildNSEC3Response(t, z, qname, 0, qHash,
		TypeNS, TypeSOA, TypeDNSKEY, TypeRRSIG)
	if err != nil {
		t.Fatalf("clean NODATA verification: %v", err)
	}
	if !report.Secure || report.NODATAProof == nil || report.NODATAProof.QType != TypeA {
		t.Fatalf("expected NODATA proof: %+v", report)
	}

	forged, _, err := buildNSEC3Response(t, z, qname, 0, qHash, TypeA, TypeNS)
	if err == nil {
		t.Fatalf("forged A bitmap accepted: %+v", forged)
	}
	if !errors.Is(err, ErrVerification) || !errors.Is(err, ErrTypeExists) {
		t.Fatalf("forged NODATA error = %v, want ErrVerification/ErrTypeExists", err)
	}

	_, _, err = buildNSEC3Response(t, z, qname, 0, qHash, TypeCNAME, TypeNS)
	if !errors.Is(err, ErrCNAMEExists) {
		t.Fatalf("CNAME bitmap forgery error = %v, want ErrCNAMEExists", err)
	}
}

func TestVerifierRejectsHighIterationNSEC3Payload(t *testing.T) {
	z := newTestZone(t)
	qname := "high-iter.example."
	qWire := mustEncodeTest(t, qname)
	ownerHash := mustNSEC3Hash(t, z.zone, 0, nil)
	bitmap := encodeTypeBitmap(TypeNS, TypeSOA)
	nsecOwner := nsec3OwnerWire(z.zone, ownerHash)
	nsecRData := nsec3RData(nil, ownerHash, 1000, bitmap)
	nsecRR := &RR{NameWire: nsecOwner, Type: TypeNSEC3, Class: ClassIN, TTL: 3600, RData: nsecRData}
	sig := signTestRRSIG(t, nsecOwner, TypeNSEC3, 3600, 2, AlgED25519, z.zskKey.KeyTag, z.zone,
		[]*RR{nsecRR}, func(input []byte) []byte { return ed25519.Sign(z.zsk, input) })
	sigWire := appendRRSIGRData(nil, sig, z.zone)
	authority := append(z.dnskeyAuthority(),
		testRRWire{Name: nsecOwner, Type: TypeNSEC3, Class: ClassIN, TTL: 3600, RData: nsecRData},
		testRRWire{Name: nsecOwner, Type: TypeRRSIG, Class: ClassIN, TTL: 3600, RData: sigWire},
	)
	raw := buildTestMessage(1, 0x8183,
		[]testQuestionWire{{Name: qWire, Type: TypeA, Class: ClassIN}}, nil, authority, nil)
	_, err := z.verifier.VerifyRaw(raw, nil)
	if !errors.Is(err, ErrNSEC3Iterations) {
		t.Fatalf("high iteration error = %v, want ErrNSEC3Iterations", err)
	}
}
