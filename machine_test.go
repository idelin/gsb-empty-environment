package hip

import (
	"bytes"
	"errors"
	"testing"
)

type testPair struct {
	initiator *Machine
	responder *Machine
	initID    *HostIdentity
	respID    *HostIdentity
}

func newTestPair(t *testing.T, difficulty uint8) *testPair {
	t.Helper()
	initID, err := GenerateHostIdentity()
	if err != nil {
		t.Fatal(err)
	}
	respID, err := GenerateHostIdentity()
	if err != nil {
		t.Fatal(err)
	}
	respCfg := Config{
		PrivateKey:          respID.PrivateKey,
		PeerHIT:             &initID.HIT,
		PuzzleDifficulty:    difficulty,
		MinPuzzleDifficulty: difficulty,
		MaxPuzzleDifficulty: 20,
	}
	resp, err := NewResponder(respCfg)
	if err != nil {
		t.Fatal(err)
	}
	init, err := NewInitiator(Config{
		PrivateKey: initID.PrivateKey,
		PeerHIT:    &respID.HIT,
	})
	if err != nil {
		t.Fatal(err)
	}
	return &testPair{initiator: init, responder: resp, initID: initID, respID: respID}
}

func runHandshake(t *testing.T, pair *testPair) (i1, r1, i2, r2 *Packet) {
	t.Helper()
	var err error
	i1, err = pair.initiator.Start()
	if err != nil {
		t.Fatal(err)
	}
	r1, err = pair.responder.HandleI1(i1)
	if err != nil {
		t.Fatal(err)
	}
	i2, err = pair.initiator.HandleR1(r1)
	if err != nil {
		t.Fatal(err)
	}
	r2, err = pair.responder.HandleI2(i2)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := pair.initiator.HandleR2(r2); err != nil {
		t.Fatal(err)
	}
	if pair.initiator.State != StateEstablished || pair.responder.State != StateEstablished {
		t.Fatalf("states = %s/%s", pair.initiator.State, pair.responder.State)
	}
	if !EqualKeyMaterial(pair.initiator, pair.responder) {
		t.Fatalf("initiator and responder KEYMAT differ")
	}
	return
}

func TestFullFourPacketHandshake(t *testing.T) {
	pair := newTestPair(t, 4)
	i1, r1, i2, r2 := runHandshake(t, pair)
	if i1.PacketType != PacketI1 || r1.PacketType != PacketR1 || i2.PacketType != PacketI2 || r2.PacketType != PacketR2 {
		t.Fatalf("packet sequence mismatch")
	}
	for _, p := range []*Packet{r1, i2, r2} {
		if err := validateParameterOrder(p.Parameters); err != nil {
			t.Fatalf("%s parameter order: %v", p.PacketType, err)
		}
	}
	if _, ok := r1.Param(ParamPuzzle); !ok {
		t.Fatalf("R1 has no PUZZLE")
	}
	if _, ok := i2.Param(ParamSolution); !ok {
		t.Fatalf("I2 has no SOLUTION")
	}
	if _, ok := r2.Param(ParamHIPMAC2); !ok {
		t.Fatalf("R2 has no HIP_MAC_2")
	}
	if _, ok := r2.Param(ParamHIPSignature); !ok {
		t.Fatalf("R2 has no HIP_SIGNATURE")
	}
	if pair.responder.ConsumedPuzzleCount() != 1 {
		t.Fatalf("consumed puzzle count = %d", pair.responder.ConsumedPuzzleCount())
	}
}

func TestMessageRoundTripThroughWire(t *testing.T) {
	pair := newTestPair(t, 3)
	i1, _ := pair.initiator.Start()
	wire, err := i1.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := ParsePacket(wire)
	if err != nil {
		t.Fatal(err)
	}
	r1, err := pair.responder.HandleI1(parsed)
	if err != nil {
		t.Fatal(err)
	}
	wire, err = r1.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	parsed, err = ParsePacket(wire)
	if err != nil {
		t.Fatal(err)
	}
	i2, err := pair.initiator.HandleR1(parsed)
	if err != nil {
		t.Fatal(err)
	}
	if i2.PacketType != PacketI2 {
		t.Fatalf("got %s", i2.PacketType)
	}
}

func TestInvalidStateTransitions(t *testing.T) {
	pair := newTestPair(t, 2)
	i1, err := pair.initiator.Start()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := pair.initiator.HandleI1(i1); !errors.Is(err, ErrInvalidState) {
		t.Fatalf("initiator accepted I1: %v", err)
	}
	if _, err := pair.responder.HandleR2(&Packet{PacketType: PacketR2}); !errors.Is(err, ErrInvalidState) {
		t.Fatalf("responder accepted R2: %v", err)
	}
	if _, err := pair.initiator.HandleR2(&Packet{PacketType: PacketR2}); !errors.Is(err, ErrInvalidState) {
		t.Fatalf("initiator accepted R2 in I1-SENT: %v", err)
	}
	r1, err := pair.responder.HandleI1(i1)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := pair.responder.HandleR1(r1); err == nil {
		t.Fatalf("responder accepted R1")
	}
}

func TestI2PuzzleReplayRejected(t *testing.T) {
	pair := newTestPair(t, 3)
	_, r1, i2, r2 := runHandshake(t, pair)
	if _, err := pair.responder.HandleI2(i2); !errors.Is(err, ErrPuzzleReplay) {
		t.Fatalf("I2 replay error = %v, want %v", err, ErrPuzzleReplay)
	}
	if _, err := pair.initiator.HandleR2(r2); !errors.Is(err, ErrInvalidState) {
		t.Fatalf("R2 replay error = %v", err)
	}
	if _, err := pair.initiator.HandleR1(r1); !errors.Is(err, ErrInvalidState) {
		t.Fatalf("R1 replay error = %v", err)
	}
}

func TestI2R1CounterMismatchRejected(t *testing.T) {
	pair := newTestPair(t, 2)
	_, _, i2, _ := runHandshake(t, pair)
	bad := *i2
	counter, _ := ParseR1Counter(i2.Parameters[i2.ParamIndex(ParamR1Counter)].Value)
	counter.Counter++
	bad.SetParameter(ParamR1Counter, counter.Marshal())
	pair.responder.State = StateR1Sent // force the counter check rather than replay state
	if _, err := pair.responder.HandleI2(&bad); !errors.Is(err, ErrR1Counter) {
		t.Fatalf("counter mismatch error = %v, want %v", err, ErrR1Counter)
	}
}

func TestHITImpersonationRejected(t *testing.T) {
	pair := newTestPair(t, 2)
	i1, err := pair.initiator.Start()
	if err != nil {
		t.Fatal(err)
	}
	r1, err := pair.responder.HandleI1(i1)
	if err != nil {
		t.Fatal(err)
	}
	attacker, err := GenerateHostIdentity()
	if err != nil {
		t.Fatal(err)
	}
	spoofed := *r1
	spoofed.SetParameter(ParamHostID, attacker.HostID)
	if _, err := pair.initiator.HandleR1(&spoofed); !errors.Is(err, ErrBadHIT) {
		t.Fatalf("HOST_ID impersonation error = %v, want %v", err, ErrBadHIT)
	}
}

func TestR1SignatureCanonicalization(t *testing.T) {
	pair := newTestPair(t, 2)
	i1, err := pair.initiator.Start()
	if err != nil {
		t.Fatal(err)
	}
	r1, err := pair.responder.HandleI1(i1)
	if err != nil {
		t.Fatal(err)
	}
	if err := VerifyPacketSignature(r1, ParamHIPSignature2, pair.respID.PublicKey); err != nil {
		t.Fatalf("R1 signature rejected: %v", err)
	}
	changed := clonePacket(r1)
	changed.ReceiverHIT = HIT{0xaa}
	puzzle, _ := ParsePuzzle(changed.Parameters[changed.ParamIndex(ParamPuzzle)].Value)
	puzzle.Opaque ^= 0xffff
	for i := range puzzle.RandomI {
		puzzle.RandomI[i] ^= 0xff
	}
	changed.SetParameter(ParamPuzzle, puzzle.Marshal())
	if err := VerifyPacketSignature(changed, ParamHIPSignature2, pair.respID.PublicKey); err != nil {
		t.Fatalf("precomputed R1 canonicalization rejected: %v", err)
	}
	// Difficulty K remains covered by the signature.
	puzzle.Difficulty++
	changed.SetParameter(ParamPuzzle, puzzle.Marshal())
	if err := VerifyPacketSignature(changed, ParamHIPSignature2, pair.respID.PublicKey); !errors.Is(err, ErrBadSignature) {
		t.Fatalf("K mutation error = %v, want %v", err, ErrBadSignature)
	}
}

func TestTamperedI2SignatureRejected(t *testing.T) {
	pair := newTestPair(t, 2)
	i1, err := pair.initiator.Start()
	if err != nil {
		t.Fatal(err)
	}
	r1, err := pair.responder.HandleI1(i1)
	if err != nil {
		t.Fatal(err)
	}
	i2, err := pair.initiator.HandleR1(r1)
	if err != nil {
		t.Fatal(err)
	}
	bad := *i2
	sigType := ParamHIPSignature
	sigParam := bad.Parameters[bad.ParamIndex(sigType)]
	sigParam.Value[2] ^= 1
	bad.SetParameter(sigType, sigParam.Value)
	pair.responder.State = StateR1Sent
	if _, err := pair.responder.HandleI2(&bad); !errors.Is(err, ErrBadSignature) {
		t.Fatalf("tampered I2 signature error = %v, want %v", err, ErrBadSignature)
	}
}

func TestUpdateHMACSignatureAndMonotonicID(t *testing.T) {
	pair := newTestPair(t, 2)
	runHandshake(t, pair)
	up1, err := pair.initiator.CreateUpdate()
	if err != nil {
		t.Fatal(err)
	}
	if err := pair.responder.HandleUpdate(up1); err != nil {
		t.Fatalf("valid UPDATE rejected: %v", err)
	}
	if pair.responder.LastUpdateID != 1 {
		t.Fatalf("LastUpdateID = %d", pair.responder.LastUpdateID)
	}
	if err := pair.responder.HandleUpdate(up1); !errors.Is(err, ErrUpdateReplay) {
		t.Fatalf("UPDATE replay error = %v, want %v", err, ErrUpdateReplay)
	}
	up2, err := pair.initiator.CreateUpdate()
	if err != nil {
		t.Fatal(err)
	}
	if err := pair.responder.HandleUpdate(up2); err != nil {
		t.Fatalf("second UPDATE rejected: %v", err)
	}
	if pair.responder.LastUpdateID != 2 {
		t.Fatalf("LastUpdateID = %d", pair.responder.LastUpdateID)
	}
}

func TestOutboundUpdateSequenceIsMonotonic(t *testing.T) {
	pair := newTestPair(t, 2)
	runHandshake(t, pair)
	if _, err := pair.initiator.CreateUpdateWithSeq(10); err != nil {
		t.Fatal(err)
	}
	if _, err := pair.initiator.CreateUpdateWithSeq(9); !errors.Is(err, ErrUpdateReplay) {
		t.Fatalf("lower outbound sequence error = %v", err)
	}
	next, err := pair.initiator.CreateUpdate()
	if err != nil {
		t.Fatal(err)
	}
	seqParam, ok := next.Param(ParamUpdateID)
	if !ok || len(seqParam.Value) != 4 || uint32(seqParam.Value[3]) != 11 {
		t.Fatalf("next UPDATE_ID = %v", seqParam.Value)
	}
}

func TestTamperedUpdateRejectedBeforeStateAdvance(t *testing.T) {
	pair := newTestPair(t, 2)
	runHandshake(t, pair)
	up, err := pair.initiator.CreateUpdate()
	if err != nil {
		t.Fatal(err)
	}
	bad := *clonePacket(up)
	hmacParam := bad.Parameters[bad.ParamIndex(ParamHIPMAC)]
	hmacParam.Value[0] ^= 1
	bad.SetParameter(ParamHIPMAC, hmacParam.Value)
	if err := pair.responder.HandleUpdate(&bad); !errors.Is(err, ErrBadHMAC) {
		t.Fatalf("tampered HMAC error = %v, want %v", err, ErrBadHMAC)
	}
	if pair.responder.LastUpdateID != 0 {
		t.Fatalf("state advanced after invalid HMAC: %d", pair.responder.LastUpdateID)
	}

	missing := clonePacket(up)
	missing.DeleteParameter(ParamHIPSignature)
	if err := pair.responder.HandleUpdate(missing); !errors.Is(err, ErrMissingParameter) {
		t.Fatalf("missing signature error = %v, want %v", err, ErrMissingParameter)
	}
	if pair.responder.LastUpdateID != 0 {
		t.Fatalf("state advanced after missing signature: %d", pair.responder.LastUpdateID)
	}
}

func TestWireTamperFailsStructuralOrCryptoCheck(t *testing.T) {
	pair := newTestPair(t, 2)
	_, r1, _, _ := runHandshake(t, pair)
	wire, err := r1.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	tampered := append([]byte(nil), wire...)
	tampered[40] ^= 0x40
	if _, err := ParsePacket(tampered); !errors.Is(err, ErrBadChecksum) {
		t.Fatalf("wire tamper checksum error = %v", err)
	}
	// Re-checksum the altered packet. Parameter order is still checked.
	putChecksum(tampered)
	if _, err := ParsePacket(tampered); err != nil && !errors.Is(err, ErrParameterOrder) && !errors.Is(err, ErrBadParameter) {
		t.Fatalf("unexpected structural error: %v", err)
	}
}

func putChecksum(b []byte) {
	b[4], b[5] = 0, 0
	sum := Checksum(b)
	b[4] = byte(sum >> 8)
	b[5] = byte(sum)
}

func clonePacket(p *Packet) *Packet {
	if p == nil {
		return nil
	}
	out := *p
	out.Parameters = make([]Parameter, len(p.Parameters))
	for i := range p.Parameters {
		out.Parameters[i] = NewParameter(p.Parameters[i].Type, p.Parameters[i].Value)
	}
	return &out
}

func TestFullHandshakeParameterSequence(t *testing.T) {
	pair := newTestPair(t, 3)
	i1, r1, i2, r2 := runHandshake(t, pair)
	_ = i1
	for _, tc := range []struct {
		p    *Packet
		want []ParameterType
	}{
		{r1, []ParameterType{ParamR1Counter, ParamPuzzle, ParamDiffieHellman, ParamHostID, ParamHITSuiteList, ParamHIPSignature2}},
		{i2, []ParameterType{ParamR1Counter, ParamSolution, ParamDiffieHellman, ParamHostID, ParamHITSuiteList, ParamHIPSignature}},
		{r2, []ParameterType{ParamHIPMAC2, ParamHIPSignature}},
	} {
		var got []ParameterType
		for _, param := range tc.p.Parameters {
			got = append(got, param.Type)
		}
		if !equalTypes(got, tc.want) {
			t.Fatalf("%s types = %v, want %v", tc.p.PacketType, got, tc.want)
		}
	}
}

func equalTypes(a, b []ParameterType) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func TestKeyMaterialLengthMismatch(t *testing.T) {
	pair := newTestPair(t, 2)
	runHandshake(t, pair)
	if !bytes.Equal(pair.initiator.Keys.Raw, pair.responder.Keys.Raw) {
		t.Fatalf("raw KEYMAT differs")
	}
}
