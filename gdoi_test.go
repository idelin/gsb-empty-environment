package gdoi_test

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"errors"
	"fmt"
	"testing"
	"time"

	gdoi "formal.local/w07-199e4d8711"
)

var testNow = time.Date(2026, 12, 7, 4, 0, 0, 0, time.UTC)

func newSigningKey(t *testing.T) (*ecdsa.PrivateKey, *ecdsa.PublicKey) {
	t.Helper()
	priv, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("generate key: %v", err)
	}
	return priv, &priv.PublicKey
}

func u16(v uint16) []byte {
	b := make([]byte, 2)
	binary.BigEndian.PutUint16(b, v)
	return b
}

func u32(v uint32) []byte {
	b := make([]byte, 4)
	binary.BigEndian.PutUint32(b, v)
	return b
}

func fixedBytes(n int, seed byte) []byte {
	b := make([]byte, n)
	for i := range b {
		b[i] = seed + byte(i)
	}
	return b
}

func ipv4Group(ip ...byte) gdoi.GroupID {
	cp := append([]byte(nil), ip...)
	return gdoi.GroupID{Type: gdoi.IDIPv4Address, Data: cp}
}

func makeSATEK(group gdoi.GroupID, spi uint32, transform uint8, keyBits int, auth uint16, lifetime uint32) *gdoi.SATEK {
	attrs := []gdoi.Attribute{
		{Type: gdoi.AttrSALifeType, Value: u16(gdoi.SALifeSeconds)},
		{Type: gdoi.AttrAuthenticationAlg, Value: u16(auth)},
		{Type: gdoi.AttrKeyLength, Value: u16(uint16(keyBits))},
	}
	if lifetime != 0 {
		attrs = append(attrs, gdoi.Attribute{Type: gdoi.AttrSALifeDuration, Value: u32(lifetime)})
	}
	return &gdoi.SATEK{
		ProtocolID:  gdoi.ProtocolIPSECESP,
		Source:      gdoi.TEKID{Type: gdoi.IDIPv4Address, Data: []byte{192, 0, 2, 1}},
		Destination: gdoi.TEKID{Type: gdoi.IDIPv4Address, Data: append([]byte(nil), group.Data...)},
		TransformID: transform,
		SPI:         spi,
		Attributes:  attrs,
	}
}

func makeSAKEK(group gdoi.GroupID, spi [16]byte) *gdoi.SAKEK {
	return &gdoi.SAKEK{
		ProtocolID:  gdoi.ProtocolIPSECESP,
		Source:      gdoi.TEKID{Type: gdoi.IDIPv4Address, Data: []byte{192, 0, 2, 1}},
		Destination: gdoi.TEKID{Type: gdoi.IDIPv4Address, Data: append([]byte(nil), group.Data...)},
		SPI:         spi,
		Attributes: []gdoi.Attribute{
			{Type: 2, Value: u16(gdoi.KEKAlgAES)},
			{Type: 3, Value: u16(256)},
			{Type: 4, Value: u32(3600)},
			{Type: 5, Value: u16(gdoi.SigHashSHA256)},
			{Type: 6, Value: u16(uint16(gdoi.SIGAlgECDSA256))},
		},
	}
}

func makeKD(spi uint32, encKey, intKey []byte, withKEK bool, kekSPI [16]byte, kekEnc, kekInt []byte) *gdoi.KeyDownload {
	kd := &gdoi.KeyDownload{Packets: []gdoi.KeyPacket{
		gdoi.NewKDKeyPacket(gdoi.KDTypeTEK, u32(spi), encKey, intKey, nil),
	}}
	if withKEK {
		kd.Packets = append(kd.Packets, gdoi.NewKDKeyPacket(gdoi.KDTypeKEK, kekSPI[:], kekEnc, nil, nil))
		_ = kekInt
	}
	return kd
}

func signMessage(t *testing.T, payloads []gdoi.Payload, hmacKey []byte, signer *ecdsa.PrivateKey) []byte {
	t.Helper()
	if hmacKey != nil {
		prefix, err := gdoi.MarshalPayloadsWithNext(gdoi.PayloadHash, payloads...)
		if err != nil {
			t.Fatalf("marshal prefix: %v", err)
		}
		mac := hmacSHA256(hmacKey, prefix)
		hashPayload, err := gdoi.MarshalPayload(gdoi.PayloadSIG, gdoi.PayloadHash, mac)
		if err != nil {
			t.Fatalf("marshal hash: %v", err)
		}
		signed := append(append([]byte(nil), prefix...), hashPayload...)
		sig, err := gdoi.SignGROUPKEYBytes(signer, signed)
		if err != nil {
			t.Fatalf("sign: %v", err)
		}
		sigPayload, err := gdoi.MarshalPayload(gdoi.PayloadNone, gdoi.PayloadSIG, gdoi.NewSIGPayload(sig).Body)
		if err != nil {
			t.Fatalf("marshal sig: %v", err)
		}
		return append(signed, sigPayload...)
	}
	prefix, err := gdoi.MarshalPayloadsWithNext(gdoi.PayloadSIG, payloads...)
	if err != nil {
		t.Fatalf("marshal prefix: %v", err)
	}
	sig, err := gdoi.SignGROUPKEYBytes(signer, prefix)
	if err != nil {
		t.Fatalf("sign: %v", err)
	}
	sigPayload, err := gdoi.MarshalPayload(gdoi.PayloadNone, gdoi.PayloadSIG, gdoi.NewSIGPayload(sig).Body)
	if err != nil {
		t.Fatalf("marshal sig: %v", err)
	}
	return append(prefix, sigPayload...)
}

func hmacSHA256(key, data []byte) []byte {
	h := sha256.New()
	// Keep this helper local so test failures do not depend on package internals.
	return hmacSum(key, data, h)
}

func hmacSum(key, data []byte, h interface {
	Write([]byte) (int, error)
	Sum([]byte) []byte
}) []byte {
	// A small wrapper around crypto/hmac is intentionally avoided here; the
	// standard HMAC construction is trivial and keeps the test independent of
	// any helper that might accidentally share a bug with production code.
	blockSize := 64
	if len(key) > blockSize {
		sum := sha256.Sum256(key)
		key = sum[:]
	}
	k := make([]byte, blockSize)
	copy(k, key)
	ipad := make([]byte, blockSize)
	opad := make([]byte, blockSize)
	for i := range ipad {
		ipad[i] = k[i] ^ 0x36
		opad[i] = k[i] ^ 0x5c
	}
	h.Write(ipad)
	h.Write(data)
	inner := h.Sum(nil)
	outer := sha256.New()
	outer.Write(opad)
	outer.Write(inner)
	return outer.Sum(nil)
}

func signRawP256(t *testing.T, priv *ecdsa.PrivateKey, data []byte) []byte {
	t.Helper()
	digest := sha256.Sum256(append([]byte("rekey"), data...))
	r, s, err := ecdsa.Sign(rand.Reader, priv, digest[:])
	if err != nil {
		t.Fatalf("sign raw: %v", err)
	}
	out := make([]byte, 64)
	r.FillBytes(out[:32])
	s.FillBytes(out[32:])
	return out
}

func pullWire(t *testing.T, group gdoi.GroupID, kekSPI [16]byte, kekEnc, kekInt []byte, seq, tekSPI uint32, signer *ecdsa.PrivateKey) []byte {
	t.Helper()
	sak := makeSAKEK(group, kekSPI)
	sakPayload, err := gdoi.NewSAKEKPayload(sak)
	if err != nil {
		t.Fatalf("marshal SAK: %v", err)
	}
	tek := makeSATEK(group, tekSPI, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 3600)
	tekPayload, err := gdoi.NewSATEKPayload(tek)
	if err != nil {
		t.Fatalf("marshal SAT: %v", err)
	}
	kdPayload, err := gdoi.NewKDPayload(makeKD(tekSPI, fixedBytes(32, 0x20), fixedBytes(32, 0x40), true, kekSPI, kekEnc, kekInt))
	if err != nil {
		t.Fatalf("marshal KD: %v", err)
	}
	payloads := []gdoi.Payload{
		gdoi.NewSAPayload(), sakPayload, tekPayload, kdPayload,
		gdoi.NewSEQPayload(seq), gdoi.NewIDPayload(group),
	}
	if signer == nil {
		raw, err := gdoi.MarshalPayloadsWithNext(gdoi.PayloadNone, payloads...)
		if err != nil {
			t.Fatalf("marshal pull: %v", err)
		}
		return raw
	}
	return signMessage(t, payloads, nil, signer)
}

func pushWire(t *testing.T, group gdoi.GroupID, seq uint32, sateks []*gdoi.SATEK, kd *gdoi.KeyDownload, hmacKey []byte, signer *ecdsa.PrivateKey, encryptKDKey []byte) []byte {
	t.Helper()
	payloads := []gdoi.Payload{gdoi.NewSEQPayload(seq), gdoi.NewSAPayload()}
	for _, tek := range sateks {
		p, err := gdoi.NewSATEKPayload(tek)
		if err != nil {
			t.Fatalf("marshal SAT: %v", err)
		}
		payloads = append(payloads, p)
	}
	var kdPayload gdoi.Payload
	var err error
	if encryptKDKey != nil {
		kdPayload, err = gdoi.EncryptKD(kd, encryptKDKey)
	} else {
		kdPayload, err = gdoi.NewKDPayload(kd)
	}
	if err != nil {
		t.Fatalf("marshal KD: %v", err)
	}
	payloads = append(payloads, kdPayload, gdoi.NewIDPayload(group))
	return signMessage(t, payloads, hmacKey, signer)
}

func newValidator(t *testing.T, pub *ecdsa.PublicKey, policy gdoi.Policy) *gdoi.Validator {
	t.Helper()
	v, err := gdoi.NewValidator(gdoi.ValidatorConfig{
		TrustedGCKS: pub,
		Policy:      policy,
		Now:         func() time.Time { return testNow },
	})
	if err != nil {
		t.Fatalf("new validator: %v", err)
	}
	return v
}

func setupPull(t *testing.T, v *gdoi.Validator, group gdoi.GroupID, kekSPI [16]byte, enc, integ []byte, seq, tekSPI uint32, signer *ecdsa.PrivateKey) {
	t.Helper()
	raw := pullWire(t, group, kekSPI, enc, integ, seq, tekSPI, signer)
	if _, err := v.ProcessPullBytes(raw); err != nil {
		t.Fatalf("process pull: %v", err)
	}
}

func TestPullPushFullFlow(t *testing.T) {
	priv, pub := newSigningKey(t)
	group := ipv4Group(10, 0, 0, 1)
	var kekSPI [16]byte
	copy(kekSPI[:], fixedBytes(16, 1))
	kekEnc := fixedBytes(32, 0x10)
	kekInt := fixedBytes(32, 0x30)

	v := newValidator(t, pub, gdoi.DefaultPolicy())
	setupPull(t, v, group, kekSPI, kekEnc, kekInt, 0, 0x1000, priv)

	pull, err := gdoi.ParseGroupKeyPull(pullWire(t, group, kekSPI, kekEnc, kekInt, 0, 0x1000, priv))
	if err != nil {
		t.Fatalf("parse pull: %v", err)
	}
	if pull.SAKEK == nil || pull.SATEKs[0].TransformID != gdoi.TransformAESCBC {
		t.Fatalf("SA wire fields not parsed")
	}
	if got := pull.SATEKs[0].KeyBits; got != 256 {
		t.Fatalf("key bits = %d", got)
	}
	if got := pull.SATEKs[0].LifetimeSeconds; got != 3600 {
		t.Fatalf("lifetime = %d", got)
	}
	if got := pull.SATEKs[0].AuthAlgorithm; got != gdoi.AuthHMACSHA256 {
		t.Fatalf("auth = %d", got)
	}

	snap, err := v.Snapshot(group)
	if err != nil {
		t.Fatalf("snapshot: %v", err)
	}
	if snap.HighestSEQ != 0 || len(snap.TEKs) != 1 || snap.KEK == nil {
		t.Fatalf("unexpected pull state: %+v", snap)
	}

	tek := makeSATEK(group, 0x2000, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 600)
	raw := pushWire(t, group, 1, []*gdoi.SATEK{tek}, makeKD(0x2000, fixedBytes(32, 0x51), fixedBytes(32, 0x61), false, kekSPI, nil, nil), kekEnc, priv, nil)
	res, err := v.ProcessPushBytes(raw)
	if err != nil {
		t.Fatalf("process push: %v", err)
	}
	if res.Sequence != 1 || len(res.Installed) != 1 {
		t.Fatalf("push result: %+v", res)
	}
	snap, err = v.Snapshot(group)
	if err != nil {
		t.Fatalf("snapshot: %v", err)
	}
	if snap.HighestSEQ != 1 || snap.TEKs[0x2000] == nil {
		t.Fatalf("TEK/SEQ not committed: %+v", snap)
	}
}

func TestReplayAndSequenceRollback(t *testing.T) {
	priv, pub := newSigningKey(t)
	group := ipv4Group(10, 0, 0, 2)
	var kekSPI [16]byte
	copy(kekSPI[:], fixedBytes(16, 9))
	kekEnc := fixedBytes(32, 0x10)
	kekInt := fixedBytes(32, 0x30)
	v := newValidator(t, pub, gdoi.DefaultPolicy())
	setupPull(t, v, group, kekSPI, kekEnc, kekInt, 5, 0x3000, priv)

	tek := makeSATEK(group, 0x3001, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 600)
	raw := pushWire(t, group, 6, []*gdoi.SATEK{tek}, makeKD(0x3001, fixedBytes(32, 0x11), fixedBytes(32, 0x31), false, kekSPI, nil, nil), kekEnc, priv, nil)
	if _, err := v.ProcessPushBytes(raw); err != nil {
		t.Fatalf("first push: %v", err)
	}
	if _, err := v.ProcessPushBytes(raw); !errors.Is(err, gdoi.ErrReplay) {
		t.Fatalf("replay error = %v", err)
	}

	rollback := makeSATEK(group, 0x3002, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 600)
	rawRollback := pushWire(t, group, 5, []*gdoi.SATEK{rollback}, makeKD(0x3002, fixedBytes(32, 0x12), fixedBytes(32, 0x32), false, kekSPI, nil, nil), kekEnc, priv, nil)
	if _, err := v.ProcessPushBytes(rawRollback); !errors.Is(err, gdoi.ErrReplay) {
		t.Fatalf("rollback error = %v", err)
	}
	snap, _ := v.Snapshot(group)
	if snap.HighestSEQ != 6 || snap.TEKs[0x3002] != nil {
		t.Fatalf("replay changed state: %+v", snap)
	}
}

func TestReplayWindowAllowsMulticastReordering(t *testing.T) {
	priv, pub := newSigningKey(t)
	group := ipv4Group(10, 0, 0, 3)
	var kekSPI [16]byte
	copy(kekSPI[:], fixedBytes(16, 0x33))
	kekEnc := fixedBytes(32, 0x10)
	kekInt := fixedBytes(32, 0x30)
	policy := gdoi.DefaultPolicy()
	policy.ReplayWindow = 4
	v := newValidator(t, pub, policy)
	setupPull(t, v, group, kekSPI, kekEnc, kekInt, 10, 0x4000, priv)

	install := func(seq, spi uint32) {
		t.Helper()
		tek := makeSATEK(group, spi, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 600)
		raw := pushWire(t, group, seq, []*gdoi.SATEK{tek}, makeKD(spi, fixedBytes(32, byte(seq)), fixedBytes(32, byte(seq)+0x20), false, kekSPI, nil, nil), kekEnc, priv, nil)
		if _, err := v.ProcessPushBytes(raw); err != nil {
			t.Fatalf("seq %d: %v", seq, err)
		}
	}
	install(12, 0x4010)
	install(14, 0x4020)
	install(13, 0x4030)
	status, _ := v.ReplayState(group)
	if status.Highest != 14 {
		t.Fatalf("highest = %d", status.Highest)
	}
	// A duplicate inside the window is still a replay.
	tek := makeSATEK(group, 0x4040, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 600)
	raw := pushWire(t, group, 13, []*gdoi.SATEK{tek}, makeKD(0x4040, fixedBytes(32, 0x71), fixedBytes(32, 0x72), false, kekSPI, nil, nil), kekEnc, priv, nil)
	if _, err := v.ProcessPushBytes(raw); !errors.Is(err, gdoi.ErrReplay) {
		t.Fatalf("duplicate window SEQ: %v", err)
	}
}

func TestWeakSuiteAndAtomicFailure(t *testing.T) {
	priv, pub := newSigningKey(t)
	group := ipv4Group(10, 0, 0, 4)
	var kekSPI [16]byte
	copy(kekSPI[:], fixedBytes(16, 0x44))
	kekEnc := fixedBytes(32, 0x10)
	kekInt := fixedBytes(32, 0x30)
	v := newValidator(t, pub, gdoi.DefaultPolicy())
	setupPull(t, v, group, kekSPI, kekEnc, kekInt, 0, 0x5000, priv)

	weak := makeSATEK(group, 0x5001, gdoi.TransformDES, 64, gdoi.AuthHMACSHA256, 600)
	raw := pushWire(t, group, 1, []*gdoi.SATEK{weak}, makeKD(0x5001, fixedBytes(8, 0x11), fixedBytes(32, 0x31), false, kekSPI, nil, nil), kekEnc, priv, nil)
	if _, err := v.ProcessPushBytes(raw); !errors.Is(err, gdoi.ErrWeakSuite) {
		t.Fatalf("weak suite error = %v", err)
	}

	good := makeSATEK(group, 0x5002, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 600)
	weak2 := makeSATEK(group, 0x5003, gdoi.Transform3DES, 192, gdoi.AuthHMACSHA256, 600)
	kd := &gdoi.KeyDownload{Packets: []gdoi.KeyPacket{
		gdoi.NewKDKeyPacket(gdoi.KDTypeTEK, u32(0x5002), fixedBytes(32, 0x12), fixedBytes(32, 0x32), nil),
		gdoi.NewKDKeyPacket(gdoi.KDTypeTEK, u32(0x5003), fixedBytes(24, 0x13), fixedBytes(32, 0x33), nil),
	}}
	raw = pushWire(t, group, 2, []*gdoi.SATEK{good, weak2}, kd, kekEnc, priv, nil)
	if _, err := v.ProcessPushBytes(raw); !errors.Is(err, gdoi.ErrWeakSuite) {
		t.Fatalf("atomic weak suite error = %v", err)
	}
	snap, _ := v.Snapshot(group)
	if snap.HighestSEQ != 0 || snap.TEKs[0x5001] != nil || snap.TEKs[0x5002] != nil {
		t.Fatalf("failed push mutated state: %+v", snap)
	}
}

func TestExpiredAndZeroLifetime(t *testing.T) {
	priv, pub := newSigningKey(t)
	group := ipv4Group(10, 0, 0, 5)
	var kekSPI [16]byte
	copy(kekSPI[:], fixedBytes(16, 0x55))
	kekEnc := fixedBytes(32, 0x10)
	kekInt := fixedBytes(32, 0x30)
	v := newValidator(t, pub, gdoi.DefaultPolicy())
	setupPull(t, v, group, kekSPI, kekEnc, kekInt, 0, 0x6000, priv)

	zeroLife := makeSATEK(group, 0x6001, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 0)
	raw := pushWire(t, group, 1, []*gdoi.SATEK{zeroLife}, makeKD(0x6001, fixedBytes(32, 0x11), fixedBytes(32, 0x31), false, kekSPI, nil, nil), kekEnc, priv, nil)
	if _, err := v.ProcessPushBytes(raw); !errors.Is(err, gdoi.ErrInvalidLifetime) {
		t.Fatalf("zero lifetime error = %v", err)
	}

	expired := makeSATEK(group, 0x6002, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 600)
	raw = pushWire(t, group, 2, []*gdoi.SATEK{expired}, makeKD(0x6002, fixedBytes(32, 0x12), fixedBytes(32, 0x32), false, kekSPI, nil, nil), kekEnc, priv, nil)
	msg, err := gdoi.ParseGroupKeyPush(raw)
	if err != nil {
		t.Fatalf("parse expired fixture: %v", err)
	}
	msg.SATEKs[0].ValidUntil = testNow.Add(-time.Minute)
	if _, err := v.ProcessPush(msg); !errors.Is(err, gdoi.ErrExpiredKey) {
		t.Fatalf("expired key error = %v", err)
	}
	snap, _ := v.Snapshot(group)
	if snap.HighestSEQ != 0 || len(snap.TEKs) != 1 {
		t.Fatalf("expired push mutated state: %+v", snap)
	}
}

func TestSignatureAndSymmetricIntegrity(t *testing.T) {
	priv, pub := newSigningKey(t)
	wrongPriv, _ := newSigningKey(t)
	group := ipv4Group(10, 0, 0, 6)
	var kekSPI [16]byte
	copy(kekSPI[:], fixedBytes(16, 0x66))
	kekEnc := fixedBytes(32, 0x10)
	kekInt := fixedBytes(32, 0x30)
	v := newValidator(t, pub, gdoi.DefaultPolicy())
	setupPull(t, v, group, kekSPI, kekEnc, kekInt, 0, 0x7000, priv)

	tek := makeSATEK(group, 0x7001, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 600)
	kd := makeKD(0x7001, fixedBytes(32, 0x11), fixedBytes(32, 0x31), false, kekSPI, nil, nil)
	// A valid message signed by the wrong key must fail before HMAC processing.
	raw := pushWire(t, group, 1, []*gdoi.SATEK{tek}, kd, kekEnc, priv, nil)
	badSig := pushWire(t, group, 1, []*gdoi.SATEK{tek}, kd, kekEnc, wrongPriv, nil)
	_ = raw
	if _, err := v.ProcessPushBytes(badSig); !errors.Is(err, gdoi.ErrBadSignature) {
		t.Fatalf("bad signature error = %v", err)
	}

	// The GCKS signature can be valid while the KEK-derived HMAC is wrong.
	badHMAC := pushWire(t, group, 2, []*gdoi.SATEK{tek}, kd, fixedBytes(32, 0x99), priv, nil)
	if _, err := v.ProcessPushBytes(badHMAC); !errors.Is(err, gdoi.ErrIntegrity) {
		t.Fatalf("HMAC error = %v", err)
	}
	plainNoHash := pushWire(t, group, 2, []*gdoi.SATEK{tek}, kd, nil, priv, nil)
	if _, err := v.ProcessPushBytes(plainNoHash); !errors.Is(err, gdoi.ErrIntegrity) {
		t.Fatalf("missing integrity error = %v", err)
	}
	snap, _ := v.Snapshot(group)
	if snap.HighestSEQ != 0 {
		t.Fatalf("integrity failure advanced SEQ: %+v", snap)
	}
}

func TestFullISAKMPHeaderPushSignature(t *testing.T) {
	priv, pub := newSigningKey(t)
	group := ipv4Group(10, 0, 0, 12)
	var kekSPI [16]byte
	copy(kekSPI[:], fixedBytes(16, 0xcc))
	kekEnc := fixedBytes(32, 0x10)
	kekInt := fixedBytes(32, 0x30)
	v := newValidator(t, pub, gdoi.DefaultPolicy())
	setupPull(t, v, group, kekSPI, kekEnc, kekInt, 0, 0xc000, priv)

	tek := makeSATEK(group, 0xc001, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 600)
	tekPayload, err := gdoi.NewSATEKPayload(tek)
	if err != nil {
		t.Fatalf("marshal SAT: %v", err)
	}
	kdPayload, err := gdoi.NewKDPayload(makeKD(0xc001, fixedBytes(32, 0x11), fixedBytes(32, 0x31), false, kekSPI, nil, nil))
	if err != nil {
		t.Fatalf("marshal KD: %v", err)
	}
	payloads := []gdoi.Payload{
		gdoi.NewSEQPayload(1), gdoi.NewSAPayload(), tekPayload,
		kdPayload, gdoi.NewIDPayload(group),
	}
	prefix, err := gdoi.MarshalPayloadsWithNext(gdoi.PayloadHash, payloads...)
	if err != nil {
		t.Fatalf("marshal prefix: %v", err)
	}
	hashPayload, err := gdoi.MarshalPayload(gdoi.PayloadSIG, gdoi.PayloadHash, make([]byte, 32))
	if err != nil {
		t.Fatalf("marshal hash: %v", err)
	}
	// The HASH value itself depends on the complete header, including its
	// final length. The SIG length is fixed at 64 octets for this vector.
	totalLen := 28 + len(prefix) + len(hashPayload) + 4 + 4 + 64
	hdr := make([]byte, 28)
	copy(hdr[0:8], fixedBytes(8, 0x03))
	copy(hdr[8:16], fixedBytes(8, 0x04))
	hdr[16] = byte(gdoi.PayloadSEQ)
	hdr[17] = 0x10
	hdr[18] = gdoi.ExchangeGroupKeyPush
	binary.BigEndian.PutUint32(hdr[24:28], uint32(totalLen))

	macPrefix := append(append([]byte(nil), hdr...), prefix...)
	mac := hmacSHA256(kekEnc, macPrefix)
	copy(hashPayload[4:], mac)
	signed := append(append(append([]byte(nil), hdr...), prefix...), hashPayload...)
	sig := signRawP256(t, priv, signed)
	sigPayload, err := gdoi.MarshalPayload(gdoi.PayloadNone, gdoi.PayloadSIG, gdoi.NewSIGPayload(sig).Body)
	if err != nil {
		t.Fatalf("marshal SIG: %v", err)
	}
	raw := append(append(append(append([]byte(nil), hdr...), prefix...), hashPayload...), sigPayload...)
	msg, err := gdoi.ParseGroupKeyPush(raw)
	if err != nil {
		t.Fatalf("parse full header push: %v", err)
	}
	if msg.Header == nil || msg.Header.ExchangeType != gdoi.ExchangeGroupKeyPush {
		t.Fatalf("missing header: %+v", msg.Header)
	}
	if _, err := v.ProcessPush(msg); err != nil {
		t.Fatalf("process full header push: %v", err)
	}
}

func TestCrossGroupIsolation(t *testing.T) {
	priv, pub := newSigningKey(t)
	groupA := ipv4Group(10, 0, 0, 7)
	groupB := ipv4Group(10, 0, 0, 8)
	var spiA, spiB [16]byte
	copy(spiA[:], fixedBytes(16, 0x77))
	copy(spiB[:], fixedBytes(16, 0x88))
	v := newValidator(t, pub, gdoi.DefaultPolicy())
	setupPull(t, v, groupA, spiA, fixedBytes(32, 0x10), fixedBytes(32, 0x30), 0, 0x8000, priv)

	// A group that has not been provisioned cannot consume a signed push.
	tekB := makeSATEK(groupB, 0x8100, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 600)
	rawB := pushWire(t, groupB, 1, []*gdoi.SATEK{tekB}, makeKD(0x8100, fixedBytes(32, 0x21), fixedBytes(32, 0x41), false, spiB, nil, nil), fixedBytes(32, 0x41), priv, nil)
	if _, err := v.ProcessPushBytes(rawB); !errors.Is(err, gdoi.ErrGroupMismatch) {
		t.Fatalf("unknown group error = %v", err)
	}
	snap, _ := v.Snapshot(groupA)
	if len(snap.TEKs) != 1 || snap.TEKs[0x8100] != nil {
		t.Fatalf("cross-group keys leaked into A: %+v", snap)
	}

	// Provision B separately. Equal TEK SPI values are legal in separate
	// groups; each group has its own cursor and TEK table.
	setupPull(t, v, groupB, spiB, fixedBytes(32, 0x20), fixedBytes(32, 0x40), 0, 0x8000, priv)
	tekA := makeSATEK(groupA, 0x8200, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 600)
	rawA := pushWire(t, groupA, 1, []*gdoi.SATEK{tekA}, makeKD(0x8200, fixedBytes(32, 0x22), fixedBytes(32, 0x42), false, spiA, nil, nil), fixedBytes(32, 0x10), priv, nil)
	if _, err := v.ProcessPushBytes(rawA); err != nil {
		t.Fatalf("group A push: %v", err)
	}
	tekB2 := makeSATEK(groupB, 0x8200, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 600)
	rawB2 := pushWire(t, groupB, 1, []*gdoi.SATEK{tekB2}, makeKD(0x8200, fixedBytes(32, 0x23), fixedBytes(32, 0x43), false, spiB, nil, nil), fixedBytes(32, 0x20), priv, nil)
	if _, err := v.ProcessPushBytes(rawB2); err != nil {
		t.Fatalf("group B push: %v", err)
	}
	// Even a correctly signed message cannot move A's key material into B:
	// validator B uses B's current KEK, so the A-key HMAC is rejected.
	tekCross := makeSATEK(groupB, 0x8300, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 600)
	rawCross := pushWire(t, groupB, 3, []*gdoi.SATEK{tekCross}, makeKD(0x8300, fixedBytes(32, 0x24), fixedBytes(32, 0x44), false, spiB, nil, nil), fixedBytes(32, 0x10), priv, nil)
	if _, err := v.ProcessPushBytes(rawCross); !errors.Is(err, gdoi.ErrIntegrity) {
		t.Fatalf("cross-group KEK error = %v", err)
	}
	snapA, _ := v.Snapshot(groupA)
	snapB, _ := v.Snapshot(groupB)
	if snapA.HighestSEQ != 1 || snapB.HighestSEQ != 1 || snapA.TEKs[0x8200] == nil || snapB.TEKs[0x8200] == nil {
		t.Fatalf("group cursors or SPI isolation incorrect")
	}
}

func TestEncryptedKDPayload(t *testing.T) {
	priv, pub := newSigningKey(t)
	group := ipv4Group(10, 0, 0, 9)
	var kekSPI [16]byte
	copy(kekSPI[:], fixedBytes(16, 0x99))
	kekEnc := fixedBytes(32, 0x10)
	kekInt := fixedBytes(32, 0x30)
	v := newValidator(t, pub, gdoi.DefaultPolicy())
	setupPull(t, v, group, kekSPI, kekEnc, kekInt, 0, 0x9000, priv)

	tek := makeSATEK(group, 0x9001, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 600)
	kd := makeKD(0x9001, fixedBytes(32, 0x11), fixedBytes(32, 0x31), false, kekSPI, nil, nil)
	raw := pushWire(t, group, 1, []*gdoi.SATEK{tek}, kd, nil, priv, kekEnc)
	if _, err := v.ProcessPushBytes(raw); err != nil {
		t.Fatalf("encrypted KD push: %v", err)
	}
	snap, _ := v.Snapshot(group)
	if snap.TEKs[0x9001] == nil || snap.HighestSEQ != 1 {
		t.Fatalf("encrypted KD not committed: %+v", snap)
	}
}

func TestSPIConflictDoesNotOverwrite(t *testing.T) {
	priv, pub := newSigningKey(t)
	group := ipv4Group(10, 0, 0, 10)
	var kekSPI [16]byte
	copy(kekSPI[:], fixedBytes(16, 0xaa))
	kekEnc := fixedBytes(32, 0x10)
	kekInt := fixedBytes(32, 0x30)
	v := newValidator(t, pub, gdoi.DefaultPolicy())
	setupPull(t, v, group, kekSPI, kekEnc, kekInt, 0, 0xa000, priv)

	tek := makeSATEK(group, 0xa001, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 600)
	raw := pushWire(t, group, 1, []*gdoi.SATEK{tek}, makeKD(0xa001, fixedBytes(32, 0x11), fixedBytes(32, 0x31), false, kekSPI, nil, nil), kekEnc, priv, nil)
	if _, err := v.ProcessPushBytes(raw); err != nil {
		t.Fatalf("first push: %v", err)
	}
	tek2 := makeSATEK(group, 0xa001, gdoi.TransformAESCBC, 256, gdoi.AuthHMACSHA256, 900)
	raw2 := pushWire(t, group, 2, []*gdoi.SATEK{tek2}, makeKD(0xa001, fixedBytes(32, 0x12), fixedBytes(32, 0x32), false, kekSPI, nil, nil), kekEnc, priv, nil)
	if _, err := v.ProcessPushBytes(raw2); !errors.Is(err, gdoi.ErrSPIConflict) {
		t.Fatalf("SPI conflict error = %v", err)
	}
	snap, _ := v.Snapshot(group)
	if snap.HighestSEQ != 1 || snap.TEKs[0xa001].Lifetime != 600*time.Second {
		t.Fatalf("SPI overwrite or SEQ advanced: %+v", snap.TEKs[0xa001])
	}
}

func TestFullISAKMPHeaderPullParsing(t *testing.T) {
	priv, pub := newSigningKey(t)
	group := ipv4Group(10, 0, 0, 11)
	var kekSPI [16]byte
	copy(kekSPI[:], fixedBytes(16, 0xbb))
	policy := gdoi.DefaultPolicy()
	policy.RequirePullSignature = false
	v := newValidator(t, pub, policy)
	_ = priv

	chain := pullWire(t, group, kekSPI, fixedBytes(32, 0x10), fixedBytes(32, 0x30), 0, 0xb000, nil)
	hdr := make([]byte, 28)
	copy(hdr[0:8], fixedBytes(8, 0x01))
	copy(hdr[8:16], fixedBytes(8, 0x02))
	hdr[16] = byte(gdoi.PayloadSA)
	hdr[17] = 0x10
	hdr[18] = gdoi.ExchangeGroupKeyPull
	binary.BigEndian.PutUint32(hdr[24:28], uint32(28+len(chain)))
	raw := append(hdr, chain...)
	msg, err := gdoi.ParseGroupKeyPull(raw)
	if err != nil {
		t.Fatalf("parse full header pull: %v", err)
	}
	if msg.Header == nil || msg.Header.ExchangeType != gdoi.ExchangeGroupKeyPull || msg.SAKEK == nil {
		t.Fatalf("header not parsed: %+v", msg.Header)
	}
	if _, err := v.ProcessPullBytes(raw); err != nil {
		t.Fatalf("process full header pull: %v", err)
	}
}

func TestMalformedPayloadChainRejected(t *testing.T) {
	raw, err := gdoi.MarshalPayloads(gdoi.NewSEQPayload(1))
	if err != nil {
		t.Fatalf("marshal: %v", err)
	}
	// Corrupt the declared payload length so it overruns the datagram.
	binary.BigEndian.PutUint16(raw[2:4], 100)
	if _, err := gdoi.ParsePayloadChain(raw, gdoi.PayloadSEQ); !errors.Is(err, gdoi.ErrMalformed) {
		t.Fatalf("malformed chain error = %v", err)
	}
}

func TestPolicyRejectsAES128Downgrade(t *testing.T) {
	p := gdoi.DefaultPolicy()
	p.MinTEKKeyBits = 256
	tek := makeSATEK(ipv4Group(1, 2, 3, 4), 0x1234, gdoi.TransformAESCBC, 128, gdoi.AuthHMACSHA256, 600)
	tek.ParseSATEKAttributes()
	if err := p.ValidateSATEK(tek, testNow); !errors.Is(err, gdoi.ErrWeakSuite) {
		t.Fatalf("AES-128 downgrade error = %v", err)
	}
}

func ExampleParseGroupKeyPush() {
	fmt.Println("parse with ParseGroupKeyPush, then validate with Validator.ProcessPush")
	// Output: parse with ParseGroupKeyPush, then validate with Validator.ProcessPush
}
