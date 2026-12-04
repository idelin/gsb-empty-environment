package mip6rrp

import (
	"bytes"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"net/netip"
	"testing"
	"time"
)

var (
	testHome = netip.MustParseAddr("2001:db8::1")
	testCoA  = netip.MustParseAddr("2001:db8:1::1")
	testCN   = netip.MustParseAddr("2001:db8:2::1")
	testKey  = []byte("Kcn-test-key")
)

func newTestCN(t *testing.T, alg HashAlgorithm, now func() time.Time) *CorrespondentNode {
	t.Helper()
	cn, err := NewCN(Config{
		Key:           testKey,
		HashAlgorithm: alg,
		Random:        bytes.NewReader(make([]byte, 4096)),
		Now:           now,
	})
	if err != nil {
		t.Fatalf("NewCN: %v", err)
	}
	return cn
}

func nonceIndexOption(home, careOf uint16) MobilityOption {
	data := make([]byte, 4)
	binary.BigEndian.PutUint16(data[0:2], home)
	binary.BigEndian.PutUint16(data[2:4], careOf)
	return MobilityOption{Type: MobilityOptionNonceIndices, Data: data}
}

type rrpResult struct {
	hot *HomeTest
	cot *CareOfTest
	kbm []byte
}

func runRRP(
	t *testing.T,
	cn *CorrespondentNode,
	home, careOf, correspondent netip.Addr,
	homeCookie, careCookie uint64,
) rrpResult {
	t.Helper()
	hot, err := cn.HandleHomeTestInit(home, &HomeTestInit{HomeInitCookie: homeCookie})
	if err != nil {
		t.Fatalf("HandleHomeTestInit: %v", err)
	}
	cot, err := cn.HandleCareOfTestInit(careOf, &CareOfTestInit{CareOfInitCookie: careCookie})
	if err != nil {
		t.Fatalf("HandleCareOfTestInit: %v", err)
	}
	if hot.HomeInitCookie != homeCookie || cot.CareOfInitCookie != careCookie {
		t.Fatalf("cookie binding failed: hot=%x cot=%x", hot.HomeInitCookie, cot.CareOfInitCookie)
	}
	kbm, err := BindingManagementKeyWithAlgorithm(cn.alg, hot.HomeKeygenToken, cot.CareOfKeygenToken)
	if err != nil {
		t.Fatalf("BindingManagementKey: %v", err)
	}
	return rrpResult{hot: hot, cot: cot, kbm: kbm}
}

type buOptions struct {
	homeToken Token
	careToken Token
	homeIndex uint16
	careIndex uint16
	altCoA    *netip.Addr
	packetSrc netip.Addr
	corresp   netip.Addr
}

func signedBindingUpdate(
	t *testing.T,
	alg HashAlgorithm,
	seq uint16,
	flags BindingUpdateFlags,
	lifetime uint32,
	opts buOptions,
) []byte {
	t.Helper()
	kbm, err := BindingManagementKeyWithAlgorithm(alg, opts.homeToken, opts.careToken)
	if err != nil {
		t.Fatalf("Kbm: %v", err)
	}
	options := []MobilityOption{nonceIndexOption(opts.homeIndex, opts.careIndex)}
	effectiveCoA := opts.packetSrc
	if opts.altCoA != nil {
		a := *opts.altCoA
		a16 := a.As16()
		options = append(options, MobilityOption{
			Type: MobilityOptionAlternateCareOfAddr,
			Data: append([]byte(nil), a16[:]...),
		})
		effectiveCoA = a
	}
	bu := &BindingUpdate{
		Sequence: seq,
		Flags:    flags,
		Lifetime: lifetime,
		Options:  options,
	}
	raw, err := bu.MarshalAuthenticated(effectiveCoA, opts.corresp, kbm, alg)
	if err != nil {
		t.Fatalf("MarshalAuthenticated: %v", err)
	}
	if err := SetChecksum(raw, opts.packetSrc, opts.corresp); err != nil {
		t.Fatalf("SetChecksum: %v", err)
	}
	return raw
}

func TestTokenDerivationVectors(t *testing.T) {
	nonce := []byte("0123456789abcdef")

	home, err := DeriveHomeKeygenToken(HashSHA1, testKey, testHome, nonce)
	if err != nil {
		t.Fatal(err)
	}
	if got := home.String(); got != "dc93038aeb34e4aa" {
		t.Fatalf("SHA-1 home token = %s", got)
	}

	careOf, err := DeriveCareOfKeygenToken(HashSHA1, testKey, testHome, nonce)
	if err != nil {
		t.Fatal(err)
	}
	if got := careOf.String(); got != "130d286abd4bcbc0" {
		t.Fatalf("SHA-1 care-of token = %s", got)
	}

	kbm := BindingManagementKey(home, careOf)
	if got := hex.EncodeToString(kbm); got != "1cc9f22a910b79238435fc34365c16419c32f97c" {
		t.Fatalf("SHA-1 Kbm = %s", got)
	}

	home256, err := DeriveHomeKeygenToken(HashSHA256, testKey, testHome, nonce)
	if err != nil {
		t.Fatal(err)
	}
	if got := home256.String(); got != "6ff329a1af5be6a0" {
		t.Fatalf("SHA-256 home token = %s", got)
	}
	care256, err := DeriveCareOfKeygenToken(HashSHA256, testKey, testHome, nonce)
	if err != nil {
		t.Fatal(err)
	}
	if got := care256.String(); got != "fadc45684416d920" {
		t.Fatalf("SHA-256 care-of token = %s", got)
	}
	kbm256, err := BindingManagementKeyWithAlgorithm(HashSHA256, home256, care256)
	if err != nil {
		t.Fatal(err)
	}
	if got := hex.EncodeToString(kbm256); got != "4a66d965e0d01a85ae799a10d763c62de1d78a25431e8acc94660df9982aa5d7" {
		t.Fatalf("SHA-256 Kbm = %s", got)
	}
}

func TestMobilityHeaderCodecAndChecksum(t *testing.T) {
	hoti := &HomeTestInit{HomeInitCookie: 0x0102030405060708}
	rawHoti, err := hoti.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	if len(rawHoti)%8 != 0 {
		t.Fatalf("HoTI length %d is not aligned", len(rawHoti))
	}
	if rawHoti[0] != NextHeaderNoNext {
		t.Fatalf("Payload Proto = %d want %d", rawHoti[0], NextHeaderNoNext)
	}
	parsedHoti, err := ParseHomeTestInit(rawHoti)
	if err != nil {
		t.Fatal(err)
	}
	if parsedHoti.HomeInitCookie != hoti.HomeInitCookie {
		t.Fatalf("cookie = %x", parsedHoti.HomeInitCookie)
	}
	if err := SetChecksum(rawHoti, testHome, testCN); err != nil {
		t.Fatal(err)
	}
	if err := VerifyChecksum(rawHoti, testHome, testCN); err != nil {
		t.Fatal(err)
	}
	rawHoti[6] ^= 0x01
	if err := VerifyChecksum(rawHoti, testHome, testCN); !errors.Is(err, ErrBadMobilityChecksum) {
		t.Fatalf("checksum corruption: %v", err)
	}

	// Every message type required by the assignment must round-trip through
	// the generic parser and expose the correct fixed fields.
	messages := []struct {
		name string
		data []byte
	}{
		{"HoTI", mustMarshal(t, &HomeTestInit{HomeInitCookie: 1})},
		{"CoTI", mustMarshal(t, &CareOfTestInit{CareOfInitCookie: 2})},
		{"HoT", mustMarshal(t, &HomeTest{HomeNonceIndex: 3, HomeInitCookie: 4, HomeKeygenToken: Token{1, 2, 3}})},
		{"CoT", mustMarshal(t, &CareOfTest{CareOfNonceIndex: 5, CareOfInitCookie: 6, CareOfKeygenToken: Token{4, 5, 6}})},
		{"BU", mustMarshal(t, &BindingUpdate{Sequence: 7, Lifetime: 8})},
		{"BA", mustMarshal(t, &BindingAcknowledgement{Status: BindingStatusSuccess, Sequence: 9, Lifetime: 10})},
	}
	for _, tc := range messages {
		msg, err := ParseMobilityMessage(tc.data)
		if err != nil {
			t.Fatalf("%s parse: %v", tc.name, err)
		}
		if int(msg.HdrExtLen)+1 != len(tc.data)/8 {
			t.Fatalf("%s HdrExtLen = %d for %d bytes", tc.name, msg.HdrExtLen, len(tc.data))
		}
	}
}

func mustMarshal(t *testing.T, m interface{ MarshalBinary() ([]byte, error) }) []byte {
	t.Helper()
	b, err := m.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func TestFullReturnRoutabilityHandshake(t *testing.T) {
	for _, alg := range []HashAlgorithm{HashSHA1, HashSHA256} {
		t.Run(alg.String(), func(t *testing.T) {
			now := time.Unix(1_000_000, 0)
			cn := newTestCN(t, alg, func() time.Time { return now })
			rr := runRRP(t, cn, testHome, testCoA, testCN, 0xaabbccddeeff0011, 0x1122334455667788)

			// The test responses must contain tokens computed from the CN's
			// nonce, not values supplied by the mobile node.
			homeNonce, err := cn.nonces.lookup(rr.hot.HomeNonceIndex)
			if err != nil {
				t.Fatal(err)
			}
			wantHome, err := DeriveHomeKeygenToken(alg, cn.key, testHome, homeNonce)
			if err != nil {
				t.Fatal(err)
			}
			if rr.hot.HomeKeygenToken != wantHome {
				t.Fatalf("home token = %s want %s", rr.hot.HomeKeygenToken, wantHome)
			}
			careNonce, err := cn.nonces.lookup(rr.cot.CareOfNonceIndex)
			if err != nil {
				t.Fatal(err)
			}
			wantCare, err := DeriveCareOfKeygenToken(alg, cn.key, testCoA, careNonce)
			if err != nil {
				t.Fatal(err)
			}
			if rr.cot.CareOfKeygenToken != wantCare {
				t.Fatalf("care-of token = %s want %s", rr.cot.CareOfKeygenToken, wantCare)
			}

			rawBU := signedBindingUpdate(t, alg, 11, BindingUpdateFlagAcknowledge, 120, buOptions{
				homeToken: rr.hot.HomeKeygenToken,
				careToken: rr.cot.CareOfKeygenToken,
				homeIndex: rr.hot.HomeNonceIndex,
				careIndex: rr.cot.CareOfNonceIndex,
				packetSrc: testCoA,
				corresp:   testCN,
			})
			result, err := cn.HandleBindingUpdate(testCoA, testCN, testHome, rawBU)
			if err != nil {
				t.Fatalf("HandleBindingUpdate: %v", err)
			}
			if result.Acknowledgement == nil || len(result.AcknowledgementBytes) == 0 {
				t.Fatal("expected an authenticated Binding Acknowledgement")
			}
			ack, err := ParseBindingAcknowledgement(result.AcknowledgementBytes)
			if err != nil {
				t.Fatal(err)
			}
			if ack.Status != BindingStatusSuccess || ack.Sequence != 11 || ack.Lifetime != 120 {
				t.Fatalf("BA fields: status=%d seq=%d life=%d", ack.Status, ack.Sequence, ack.Lifetime)
			}
			if err := AuthenticateBindingAcknowledgement(
				ack, result.AcknowledgementBytes, testCoA, testCN, rr.kbm, alg,
			); err != nil {
				t.Fatalf("BA authenticator: %v", err)
			}

			binding, ok := cn.Binding(testHome)
			if !ok || !binding.ActiveAt(now) {
				t.Fatalf("binding was not installed: %+v", binding)
			}
			if binding.CareOfAddress != testCoA || binding.Sequence != 11 {
				t.Fatalf("binding = %+v", binding)
			}
		})
	}
}

func TestNonceRotationTransitionAndExpiry(t *testing.T) {
	now := time.Unix(2_000_000, 0)
	cn, err := NewCN(Config{
		Key:           testKey,
		HashAlgorithm: HashSHA1,
		Random:        bytes.NewReader(make([]byte, 4096)),
		Now:           func() time.Time { return now },
		NonceLifetime: 30 * time.Second,
		NonceRotation: time.Hour,
		NonceHistory:  2,
	})
	if err != nil {
		t.Fatal(err)
	}

	hot, err := cn.HandleHomeTestInit(testHome, &HomeTestInit{HomeInitCookie: 1})
	if err != nil {
		t.Fatal(err)
	}
	oldIndex := hot.HomeNonceIndex
	oldNonce, err := cn.nonces.lookup(oldIndex)
	if err != nil {
		t.Fatal(err)
	}
	oldToken, _ := DeriveHomeKeygenToken(HashSHA1, testKey, testHome, oldNonce)

	// Rotate before the CoTI. The old home nonce remains valid during the
	// grace window, while new tests use the new index.
	newIndex := cn.RotateNonce()
	if newIndex == oldIndex {
		t.Fatal("nonce index did not rotate")
	}
	cot, err := cn.HandleCareOfTestInit(testCoA, &CareOfTestInit{CareOfInitCookie: 2})
	if err != nil {
		t.Fatal(err)
	}
	if cot.CareOfNonceIndex != newIndex {
		t.Fatalf("CoT index = %d want %d", cot.CareOfNonceIndex, newIndex)
	}
	kbm, err := BindingManagementKeyWithAlgorithm(HashSHA1, oldToken, cot.CareOfKeygenToken)
	if err != nil {
		t.Fatal(err)
	}
	rawBU := signedBindingUpdate(t, HashSHA1, 1, BindingUpdateFlagAcknowledge, 60, buOptions{
		homeToken: oldToken,
		careToken: cot.CareOfKeygenToken,
		homeIndex: oldIndex,
		careIndex: newIndex,
		packetSrc: testCoA,
		corresp:   testCN,
	})
	if _, err := cn.HandleBindingUpdate(testCoA, testCN, testHome, rawBU); err != nil {
		t.Fatalf("BU across nonce rotation: %v", err)
	}
	if got := hex.EncodeToString(kbm); got == "" {
		t.Fatal(got)
	}

	now = now.Add(31 * time.Second)
	cn.ExpireNonces()
	_, err = cn.HandleBindingUpdate(testCoA, testCN, testHome, rawBU)
	if !errors.Is(err, ErrStaleNonceIndex) {
		t.Fatalf("expired nonce replay error = %v", err)
	}
}

func TestMissingCareOfPathCannotAuthorizeBinding(t *testing.T) {
	now := time.Unix(3_000_000, 0)
	cn := newTestCN(t, HashSHA1, func() time.Time { return now })
	hot, err := cn.HandleHomeTestInit(testHome, &HomeTestInit{HomeInitCookie: 0x1234})
	if err != nil {
		t.Fatal(err)
	}

	// Model an attacker who somehow computes a valid care-of token but never
	// completed the CoTI/CoT exchange. The explicit dual-path record check must
	// still refuse the binding.
	nonce, err := cn.nonces.lookup(hot.HomeNonceIndex)
	if err != nil {
		t.Fatal(err)
	}
	careToken, err := DeriveCareOfKeygenToken(HashSHA1, cn.key, testCoA, nonce)
	if err != nil {
		t.Fatal(err)
	}
	rawBU := signedBindingUpdate(t, HashSHA1, 1, BindingUpdateFlagAcknowledge, 60, buOptions{
		homeToken: hot.HomeKeygenToken,
		careToken: careToken,
		homeIndex: hot.HomeNonceIndex,
		careIndex: hot.HomeNonceIndex,
		packetSrc: testCoA,
		corresp:   testCN,
	})
	_, err = cn.HandleBindingUpdate(testCoA, testCN, testHome, rawBU)
	if !errors.Is(err, ErrTestNotCompleted) {
		t.Fatalf("missing care-of path error = %v", err)
	}
}

func TestOffPathCoARedirectionRejected(t *testing.T) {
	now := time.Unix(4_000_000, 0)
	cn := newTestCN(t, HashSHA1, func() time.Time { return now })
	attackerCoA := netip.MustParseAddr("2001:db8:dead::1")

	// The attacker can initiate a home test for the victim's HoA (spoofed
	// source) and a care-of test for an address it controls.
	hot, err := cn.HandleHomeTestInit(testHome, &HomeTestInit{HomeInitCookie: 11})
	if err != nil {
		t.Fatal(err)
	}
	cot, err := cn.HandleCareOfTestInit(attackerCoA, &CareOfTestInit{CareOfInitCookie: 12})
	if err != nil {
		t.Fatal(err)
	}

	// Redirecting the BU to the victim while presenting only the attacker's
	// care-of test cannot install a binding.
	rawBU := signedBindingUpdate(t, HashSHA1, 1, BindingUpdateFlagAcknowledge, 120, buOptions{
		homeToken: hot.HomeKeygenToken,
		careToken: cot.CareOfKeygenToken,
		homeIndex: hot.HomeNonceIndex,
		careIndex: cot.CareOfNonceIndex,
		altCoA:    &testCoA,
		packetSrc: attackerCoA,
		corresp:   testCN,
	})
	_, err = cn.HandleBindingUpdate(attackerCoA, testCN, testHome, rawBU)
	if !errors.Is(err, ErrTestNotCompleted) {
		t.Fatalf("redirect without care-of path error = %v", err)
	}

	// Even if a spoofed CoTI creates a care-of test record for the victim, an
	// attacker cannot produce the victim's token. A BU authenticated with the
	// attacker's token must fail MAC verification.
	victimCoT, err := cn.HandleCareOfTestInit(testCoA, &CareOfTestInit{CareOfInitCookie: 13})
	if err != nil {
		t.Fatal(err)
	}
	rawBU = signedBindingUpdate(t, HashSHA1, 2, BindingUpdateFlagAcknowledge, 120, buOptions{
		homeToken: hot.HomeKeygenToken,
		careToken: cot.CareOfKeygenToken, // attacker knows this, not victim token
		homeIndex: hot.HomeNonceIndex,
		careIndex: victimCoT.CareOfNonceIndex,
		altCoA:    &testCoA,
		packetSrc: attackerCoA,
		corresp:   testCN,
	})
	_, err = cn.HandleBindingUpdate(attackerCoA, testCN, testHome, rawBU)
	if !errors.Is(err, ErrInvalidAuthenticator) {
		t.Fatalf("forged redirect error = %v", err)
	}

	// Replacing the packet's source CoA without touching the signed BU has the
	// same effect: CN derives a different care-of token and the MAC fails.
	sourceSwap := signedBindingUpdate(t, HashSHA1, 4, BindingUpdateFlagAcknowledge, 120, buOptions{
		homeToken: hot.HomeKeygenToken,
		careToken: cot.CareOfKeygenToken,
		homeIndex: hot.HomeNonceIndex,
		careIndex: cot.CareOfNonceIndex,
		packetSrc: attackerCoA,
		corresp:   testCN,
	})
	_, err = cn.HandleBindingUpdate(testCoA, testCN, testHome, sourceSwap)
	if !errors.Is(err, ErrInvalidAuthenticator) {
		t.Fatalf("source CoA substitution error = %v", err)
	}

	// A valid MAC over one alternate CoA cannot be retargeted by editing the
	// Alternate Care-of Address option in flight.
	signed := signedBindingUpdate(t, HashSHA1, 3, BindingUpdateFlagAcknowledge, 120, buOptions{
		homeToken: hot.HomeKeygenToken,
		careToken: cot.CareOfKeygenToken,
		homeIndex: hot.HomeNonceIndex,
		careIndex: cot.CareOfNonceIndex,
		altCoA:    &attackerCoA,
		packetSrc: attackerCoA,
		corresp:   testCN,
	})
	if _, err := cn.HandleBindingUpdate(attackerCoA, testCN, testHome, append([]byte(nil), signed...)); err != nil {
		t.Fatalf("baseline alternate-CoA BU: %v", err)
	}
	// Recompute the option-free authentication input by swapping the address
	// carried in the option, leaving the authenticator untouched.
	parsed, err := ParseBindingUpdate(signed)
	if err != nil {
		t.Fatal(err)
	}
	for _, opt := range parsed.Options {
		if opt.Type == MobilityOptionAlternateCareOfAddr {
			a16 := testCoA.As16()
			copy(signed[opt.Offset+2:opt.Offset+18], a16[:])
			break
		}
	}
	_, err = cn.HandleBindingUpdate(attackerCoA, testCN, testHome, signed)
	if !errors.Is(err, ErrInvalidAuthenticator) {
		t.Fatalf("in-flight CoA rewrite error = %v", err)
	}
}

func TestSequenceNumberModuloOrdering(t *testing.T) {
	now := time.Unix(5_000_000, 0)
	cn := newTestCN(t, HashSHA1, func() time.Time { return now })
	rr := runRRP(t, cn, testHome, testCoA, testCN, 1, 2)

	makeBU := func(seq uint16) []byte {
		return signedBindingUpdate(t, HashSHA1, seq, BindingUpdateFlagAcknowledge, 120, buOptions{
			homeToken: rr.hot.HomeKeygenToken,
			careToken: rr.cot.CareOfKeygenToken,
			homeIndex: rr.hot.HomeNonceIndex,
			careIndex: rr.cot.CareOfNonceIndex,
			packetSrc: testCoA,
			corresp:   testCN,
		})
	}

	if _, err := cn.HandleBindingUpdate(testCoA, testCN, testHome, makeBU(0xffff)); err != nil {
		t.Fatalf("initial sequence: %v", err)
	}
	if _, err := cn.HandleBindingUpdate(testCoA, testCN, testHome, makeBU(0x0000)); err != nil {
		t.Fatalf("wrapped sequence: %v", err)
	}
	if _, err := cn.HandleBindingUpdate(testCoA, testCN, testHome, makeBU(0xffff)); !errors.Is(err, ErrSequenceRollback) {
		t.Fatalf("rollback error = %v", err)
	}
	if _, err := cn.HandleBindingUpdate(testCoA, testCN, testHome, makeBU(0x0000)); !errors.Is(err, ErrSequenceReplay) {
		t.Fatalf("replay error = %v", err)
	}
}

func TestUnauthenticatedAndMalformedOptionsRejected(t *testing.T) {
	now := time.Unix(6_000_000, 0)
	cn := newTestCN(t, HashSHA1, func() time.Time { return now })
	rr := runRRP(t, cn, testHome, testCoA, testCN, 3, 4)

	bu := &BindingUpdate{
		Sequence: 1,
		Flags:    BindingUpdateFlagAcknowledge,
		Lifetime: 60,
		Options:  []MobilityOption{nonceIndexOption(rr.hot.HomeNonceIndex, rr.cot.CareOfNonceIndex)},
	}
	raw, err := bu.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	if _, err := cn.HandleBindingUpdate(testCoA, testCN, testHome, raw); !errors.Is(err, ErrMissingAuthenticator) {
		t.Fatalf("missing auth error = %v", err)
	}

	// An authenticator that is not last is invalid even if its bytes happen to
	// match. Append a PadN after the authenticator and extend HdrExtLen.
	valid := signedBindingUpdate(t, HashSHA1, 2, BindingUpdateFlagAcknowledge, 60, buOptions{
		homeToken: rr.hot.HomeKeygenToken,
		careToken: rr.cot.CareOfKeygenToken,
		homeIndex: rr.hot.HomeNonceIndex,
		careIndex: rr.cot.CareOfNonceIndex,
		packetSrc: testCoA,
		corresp:   testCN,
	})
	badRaw := append(append([]byte(nil), valid...), byte(MobilityOptionPadN), 6, 0, 0, 0, 0, 0, 0)
	badRaw[1]++
	if _, err := cn.HandleBindingUpdate(testCoA, testCN, testHome, badRaw); !errors.Is(err, ErrAuthOptionNotLast) {
		t.Fatalf("auth-not-last error = %v", err)
	}

	truncated := []byte{NextHeaderNoNext, 0, byte(MHTypeHomeTestInit), 0, 0, 0, 0, 0}
	if _, err := ParseMobilityMessage(truncated); !errors.Is(err, ErrTruncatedMobilityHeader) {
		t.Fatalf("truncated header error = %v", err)
	}
}

func TestSequenceComparison(t *testing.T) {
	cases := []struct {
		a, b uint16
		want bool
	}{
		{1, 0, true},
		{0, 0xffff, true},
		{0xffff, 0, false},
		{0, 0, false},
		{0x8000, 0, false},
	}
	for _, tc := range cases {
		if got := sequenceGreaterThan(tc.a, tc.b); got != tc.want {
			t.Fatalf("seqGreaterThan(%#x,%#x)=%v want %v", tc.a, tc.b, got, tc.want)
		}
	}
}
