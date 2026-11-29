package rpki

import (
	"errors"
	"math/big"
	"testing"
)

func TestParseTLVRejectsTrailingBytes(t *testing.T) {
	good := derSequence(derInt64(1))
	if _, err := parseTLV(good); err != nil {
		t.Fatalf("valid SEQUENCE rejected: %v", err)
	}
	if _, err := parseTLV(append(append([]byte{}, good...), 0x00)); !errors.Is(err, ErrDER) {
		t.Fatalf("trailing byte: want ErrDER, got %v", err)
	}
}

func TestParseTLVRejectsIndefiniteAndNonCanonicalLength(t *testing.T) {
	good := derSequence(derInt64(7))

	if _, err := parseTLV(withIndefiniteLength(good)); !errors.Is(err, ErrDER) {
		t.Fatalf("indefinite length: want ErrDER, got %v", err)
	}
	if _, err := parseTLV(withNonCanonicalLength(good)); !errors.Is(err, ErrDER) {
		t.Fatalf("non-canonical length: want ErrDER, got %v", err)
	}

	// Long-form length with leading zero octet: 0x82 0x00 0x03.
	bad := append([]byte{0x30, 0x82, 0x00, 0x03}, good[2:]...)
	if _, err := parseTLV(bad); !errors.Is(err, ErrDER) {
		t.Fatalf("leading-zero long length: want ErrDER, got %v", err)
	}

	// Reserved 0xff length octet.
	bad = append([]byte{0x30, 0xff}, good[2:]...)
	if _, err := parseTLV(bad); !errors.Is(err, ErrDER) {
		t.Fatalf("reserved length octet: want ErrDER, got %v", err)
	}

	// Truncated encodings.
	for _, cut := range [][]byte{
		{0x30},
		{0x30, 0x82, 0x01},
		{0x30, 0x05, 0x02, 0x01},
	} {
		if _, err := parseTLV(cut); err == nil {
			t.Fatalf("truncated input %x accepted", cut)
		}
	}
}

func TestParseSetOfRejectsMisorderedMembers(t *testing.T) {
	a := derInt64(1)
	b := derInt64(2)
	ordered := derSetSorted(a, b)
	nodes, err := parseTLV(ordered)
	if err != nil {
		t.Fatalf("ordered SET: %v", err)
	}
	if _, err := parseSetOf(nodes.value); err != nil {
		t.Fatalf("ordered SET rejected: %v", err)
	}

	misordered := derSet(b, a)
	nodes, err = parseTLV(misordered)
	if err != nil {
		t.Fatalf("misordered SET parse: %v", err)
	}
	if _, err := parseSetOf(nodes.value); !errors.Is(err, ErrDER) {
		t.Fatalf("misordered SET: want ErrDER, got %v", err)
	}
}

func TestParseDERIntegerMinimalEncoding(t *testing.T) {
	valid := []struct {
		der []byte
		val int64
	}{
		{derInt64(0), 0},
		{derInt64(127), 127},
		{derInt64(128), 128},
		{derInteger(new(big.Int).SetBytes([]byte{0x00, 0x80})), 128},
	}
	for _, tc := range valid {
		node, err := parseTLV(tc.der)
		if err != nil {
			t.Fatalf("valid INTEGER %x: %v", tc.der, err)
		}
		got, err := parseDERInteger(node.value)
		if err != nil {
			t.Fatalf("parseDERInteger %x: %v", tc.der, err)
		}
		if got.Int64() != tc.val {
			t.Fatalf("INTEGER value: want %d, got %d", tc.val, got.Int64())
		}
	}

	// Superfluous leading 0x00 and 0xff.
	for _, raw := range [][]byte{
		{0x02, 0x02, 0x00, 0x01},
		{0x02, 0x02, 0xff, 0x80},
		{0x02, 0x00},
	} {
		node, err := parseTLV(raw)
		if err != nil {
			t.Fatalf("setup parse %x: %v", raw, err)
		}
		if _, err := parseDERInteger(node.value); !errors.Is(err, ErrDER) {
			t.Fatalf("non-minimal INTEGER %x: want ErrDER, got %v", raw, err)
		}
	}

	// Negative INTEGER rejected by the non-negative helper.
	negative := derInteger(big.NewInt(-5))
	node, _ := parseTLV(negative)
	got, err := parseDERInteger(node.value)
	if err != nil {
		t.Fatalf("negative INTEGER should parse structurally: %v", err)
	}
	if got.Sign() >= 0 {
		t.Fatalf("expected negative value, got %s", got)
	}
	if _, err := parseNonNegativeInteger(node.value); !errors.Is(err, ErrDER) {
		t.Fatalf("negative INTEGER: want ErrDER, got %v", err)
	}
}

func TestParseGeneralizedAndUTCTime(t *testing.T) {
	ok, err := parseTLV(derGeneralizedTime("20261130100000Z"))
	if err != nil {
		t.Fatal(err)
	}
	gt, err := parseGeneralizedTime(ok)
	if err != nil {
		t.Fatalf("valid GeneralizedTime: %v", err)
	}
	if gt.Year() != 2026 {
		t.Fatalf("year = %d", gt.Year())
	}

	for _, bad := range []string{"20261130100000", "20261130100000.5Z", "20261130100000+0800"} {
		node, perr := parseTLV(derGeneralizedTime(bad))
		if perr != nil {
			t.Fatalf("setup %q: %v", bad, perr)
		}
		if _, err := parseGeneralizedTime(node); !errors.Is(err, ErrDER) {
			t.Fatalf("GeneralizedTime %q: want ErrDER, got %v", bad, err)
		}
	}

	node, err := parseTLV(derUTCTime("261130100000Z"))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := parseUTCTime(node); err != nil {
		t.Fatalf("valid UTCTime: %v", err)
	}
}

func TestParseIA5StringRejectsNonASCII(t *testing.T) {
	node, err := parseTLV(derIA5String("ok-name"))
	if err != nil {
		t.Fatal(err)
	}
	if got, err := parseIA5String(node); err != nil || got != "ok-name" {
		t.Fatalf("IA5 round trip: %q, %v", got, err)
	}

	bad := derTLV(tagIA5String, []byte{0x41, 0xff})
	node, err = parseTLV(bad)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := parseIA5String(node); !errors.Is(err, ErrDER) {
		t.Fatalf("non-ASCII IA5: want ErrDER, got %v", err)
	}
}

func TestCheckOIDRejectsNonMinimalEncoding(t *testing.T) {
	// SHA-256 OID is minimal; accept it.
	if err := checkOID(oidSHA256); err != nil {
		t.Fatalf("canonical OID rejected: %v", err)
	}
	// 0x80 0x01 encodes sub-identifier 1 non-minimally.
	if err := checkOID([]byte{0x2a, 0x80, 0x01}); !errors.Is(err, ErrDER) {
		t.Fatalf("non-minimal OID: want ErrDER, got %v", err)
	}
	if err := checkOID(nil); !errors.Is(err, ErrDER) {
		t.Fatalf("empty OID: want ErrDER, got %v", err)
	}
}
