package ipam

import (
	"math/big"
	"math/rand"
	"testing"
)

func max128() Uint128 { return Uint128{Hi: ^uint64(0), Lo: ^uint64(0)} }

func u128ToBig(u Uint128) *big.Int {
	raw := u.ToBytes()
	return new(big.Int).SetBytes(raw[:])
}

func bigToU128(b *big.Int) Uint128 {
	var buf [16]byte
	raw := b.Bytes()
	if len(raw) > 16 {
		raw = raw[len(raw)-16:]
	}
	copy(buf[16-len(raw):], raw)
	return U128FromBytes(buf[:])
}

func TestU128ArithmeticRandom(t *testing.T) {
	rng := rand.New(rand.NewSource(1))
	two128 := new(big.Int).Lsh(big.NewInt(1), 128)
	for i := 0; i < 5000; i++ {
		x := Uint128{Hi: rng.Uint64(), Lo: rng.Uint64()}
		y := Uint128{Hi: rng.Uint64(), Lo: rng.Uint64()}
		bx, by := u128ToBig(x), u128ToBig(y)

		sum, sumOverflow := x.Add(y)
		bSum := new(big.Int).Add(bx, by)
		if bSum.Cmp(two128) >= 0 != sumOverflow {
			t.Fatalf("Add overflow mismatch %v+%v", x, y)
		}
		if !sumOverflow && u128ToBig(sum).Cmp(bSum) != 0 {
			t.Fatalf("Add mismatch %v+%v", x, y)
		}

		diff, diffUnder := x.Sub(y)
		bDiff := new(big.Int).Sub(bx, by)
		if bDiff.Sign() < 0 != diffUnder {
			t.Fatalf("Sub underflow mismatch %v-%v", x, y)
		}
		if !diffUnder && u128ToBig(diff).Cmp(bDiff) != 0 {
			t.Fatalf("Sub mismatch %v-%v", x, y)
		}

		prod, prodOverflow := x.Mul(y)
		bProd := new(big.Int).Mul(bx, by)
		if bProd.Cmp(two128) >= 0 != prodOverflow {
			t.Fatalf("Mul overflow mismatch %v*%v big=%s", x, y, bProd)
		}
		if !prodOverflow && u128ToBig(prod).Cmp(bProd) != 0 {
			t.Fatalf("Mul mismatch %v*%v", x, y)
		}

		if !y.IsZero() {
			q, ok := x.Div(y)
			if !ok {
				t.Fatalf("Div rejected non-zero divisor %v/%v", x, y)
			}
			bQ, bR := new(big.Int).QuoRem(bx, by, new(big.Int))
			if u128ToBig(q).Cmp(bQ) != 0 {
				t.Fatalf("Div mismatch %v/%v", x, y)
			}
			r, ok := x.Rem(y)
			if !ok || u128ToBig(r).Cmp(bR) != 0 {
				t.Fatalf("Rem mismatch %v%%%v", x, y)
			}
		}
	}
}

func TestU128Boundaries(t *testing.T) {
	max := max128()
	if _, ok := max.Inc(); !ok {
		t.Fatal("max Uint128 increment must overflow")
	}
	if _, ok := max.Add(U128From64(1)); !ok {
		t.Fatal("max + 1 must overflow")
	}
	if _, ok := Zero128().Sub(U128From64(1)); !ok {
		t.Fatal("0 - 1 must underflow")
	}
	if _, ok := max.Div(Zero128()); ok {
		t.Fatal("division by zero must report failure")
	}
	if _, ok := max.Rem(Zero128()); ok {
		t.Fatal("modulo by zero must report failure")
	}

	// max / (2^64) exercises the wide-divisor long-division path.
	wide := U128(1, 0)
	q, ok := max.Div(wide)
	if !ok || !q.Equals(max128().Rsh(64)) {
		t.Fatalf("wide divisor quotient wrong: %v", q)
	}
	r, ok := max.Rem(wide)
	if !ok || !r.Equals(Uint128{Lo: ^uint64(0)}) {
		t.Fatalf("wide divisor remainder wrong: %v", r)
	}
}

func TestU128ShiftsBytesAndDecimal(t *testing.T) {
	one := U128From64(1)
	if !one.Lsh(64).Equals(Uint128{Hi: 1}) {
		t.Fatal("1<<64 wrong")
	}
	if !one.Lsh(128).IsZero() {
		t.Fatal("1<<128 must be zero")
	}
	shifted := Uint128{Hi: 1}.Rsh(64)
	if !shifted.Equals(one) {
		t.Fatal("2^64 >> 64 wrong")
	}
	if !one.Lsh(127).Rsh(127).Equals(one) {
		t.Fatal("128-bit round trip shift wrong")
	}

	v := Uint128{Hi: 0x0102030405060708, Lo: 0x090A0B0C0D0E0F10}
	raw := v.ToBytes()
	expected := [16]byte{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}
	if raw != expected {
		t.Fatalf("ToBytes mismatch: %v", raw)
	}
	if !U128FromBytes(raw[:]).Equals(v) {
		t.Fatal("FromBytes round trip mismatch")
	}

	cases := map[Uint128]string{
		Zero128():             "0",
		one:                   "1",
		{Lo: 1000000000000}:   "1000000000000",
		Uint128{Hi: 1}:        "18446744073709551616",
		max128():              "340282366920938463463374607431768211455",
		Uint128{Hi: 1, Lo: 5}: "18446744073709551621",
	}
	for u, want := range cases {
		if got := u.String(); got != want {
			t.Fatalf("String(%v) = %q want %q", u, got, want)
		}
		if u128ToBig(u).String() != want {
			t.Fatalf("decimal %q disagrees with math/big", want)
		}
	}
}
