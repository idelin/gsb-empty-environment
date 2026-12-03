package theta_test

import (
	"encoding"
	"errors"
	"reflect"
	"testing"

	theta "prescreen.local/ps-9e30909d60/theta"
)

var (
	_ encoding.BinaryMarshaler   = (*theta.Sketch)(nil)
	_ encoding.BinaryUnmarshaler = (*theta.Sketch)(nil)
)

func TestSerializeRoundTripConverged(t *testing.T) {
	s := theta.New(10, theta.WithSeed(4242)) // k = 1024
	for i := 0; i < 5000; i++ {
		s.UpdateUint64(uint64(i*7 + 1))
	}
	if s.Count() != 1024 || s.Theta() >= 1 {
		t.Fatalf("setup should be converged: count=%d theta=%v", s.Count(), s.Theta())
	}

	data, err := s.MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}
	wantSize := 36 + 8*s.Count() + 4 // header + entries + CRC32 trailer
	if len(data) != wantSize {
		t.Fatalf("serialized size = %d, want %d (compact header + entries)", len(data), wantSize)
	}

	got, err := theta.Deserialize(data)
	if err != nil {
		t.Fatalf("Deserialize: %v", err)
	}
	if got.LGK() != s.LGK() || got.K() != s.K() || got.Seed() != s.Seed() {
		t.Fatalf("header mismatch: lgK %d/%d k %d/%d seed %d/%d",
			got.LGK(), s.LGK(), got.K(), s.K(), got.Seed(), s.Seed())
	}
	if got.Theta() != s.Theta() {
		t.Fatalf("theta round trip: %v vs %v", got.Theta(), s.Theta())
	}
	if !reflect.DeepEqual(got.Entries(), s.Entries()) {
		t.Fatal("entries round trip mismatch")
	}
	if got.Estimate() != s.Estimate() {
		t.Fatalf("estimate round trip: %v vs %v", got.Estimate(), s.Estimate())
	}

	receiver := theta.New(3)
	if err := receiver.UnmarshalBinary(data); err != nil {
		t.Fatalf("UnmarshalBinary method: %v", err)
	}
	if !reflect.DeepEqual(receiver.Entries(), s.Entries()) {
		t.Fatal("method UnmarshalBinary entries mismatch")
	}

	data2, err := theta.Serialize(s)
	if err != nil || !reflect.DeepEqual(data2, data) {
		t.Fatal("Serialize wrapper mismatch")
	}
}

func TestSerializeEmptyAndExact(t *testing.T) {
	for _, lgK := range []int{0, 4, 12} {
		s := theta.New(lgK)
		data, err := s.MarshalBinary()
		if err != nil {
			t.Fatal(err)
		}
		got, err := theta.Deserialize(data)
		if err != nil {
			t.Fatalf("lgK=%d deserialize: %v", lgK, err)
		}
		if !got.IsEmpty() || got.LGK() != lgK || got.Estimate() != 0 || got.Theta() != 1 {
			t.Fatalf("lgK=%d empty round trip wrong: %+v", lgK, got)
		}
	}

	s := theta.New(12, theta.WithSeed(99))
	s.UpdateString("only-a-few")
	data, _ := s.MarshalBinary()
	got, err := theta.Deserialize(data)
	if err != nil {
		t.Fatal(err)
	}
	if got.Theta() != 1 || got.Estimate() != 1 || !reflect.DeepEqual(got.Entries(), s.Entries()) {
		t.Fatalf("exact sketch round trip wrong: theta=%v est=%v", got.Theta(), got.Estimate())
	}
}

func TestDeserializeRejectsBadImages(t *testing.T) {
	valid, err := theta.New(6).MarshalBinary()
	if err != nil {
		t.Fatal(err)
	}

	if _, err := theta.Deserialize(valid[:10]); !errors.Is(err, theta.ErrInvalidFormat) {
		t.Fatalf("truncated: want ErrInvalidFormat, got %v", err)
	}

	badMagic := append([]byte(nil), valid...)
	badMagic[0] = 'X'
	if _, err := theta.Deserialize(badMagic); !errors.Is(err, theta.ErrInvalidFormat) {
		t.Fatalf("bad magic: got %v", err)
	}

	badVersion := append([]byte(nil), valid...)
	badVersion[4] = 99
	if _, err := theta.Deserialize(badVersion); !errors.Is(err, theta.ErrInvalidFormat) {
		t.Fatalf("bad version: got %v", err)
	}

	badLength := append([]byte(nil), valid...)
	badLength = append(badLength, 0)
	if _, err := theta.Deserialize(badLength); !errors.Is(err, theta.ErrInvalidFormat) {
		t.Fatalf("length mismatch: got %v", err)
	}

	nonEmpty := theta.New(4)
	for i := uint64(1); i <= 5; i++ {
		nonEmpty.UpdateHash(i * 1000)
	}
	img, _ := nonEmpty.MarshalBinary()
	corrupt := append([]byte(nil), img...)
	corrupt[len(corrupt)-1] ^= 0xFF
	if _, err := theta.Deserialize(corrupt); err == nil {
		t.Fatal("corrupted entry image should be rejected")
	}

	if _, err := theta.Serialize(nil); !errors.Is(err, theta.ErrInvalidFormat) {
		t.Fatalf("Serialize(nil): got %v", err)
	}
}

// TestSerializedSketchesRemainCombinable verifies that a serialized and
// deserialized sketch participates correctly in set algebra.
func TestSerializedSketchesRemainCombinable(t *testing.T) {
	A := theta.New(8, theta.WithSeed(theta.DefaultSeed))
	B := theta.New(8, theta.WithSeed(theta.DefaultSeed))
	for i := 0; i < 3000; i++ {
		A.UpdateUint64(uint64(i))
		B.UpdateUint64(uint64(i + 1000))
	}
	aBytes, _ := A.MarshalBinary()
	bBytes, _ := B.MarshalBinary()
	A2, err := theta.Deserialize(aBytes)
	if err != nil {
		t.Fatal(err)
	}
	B2, err := theta.Deserialize(bBytes)
	if err != nil {
		t.Fatal(err)
	}
	u1 := theta.Union(A, B)
	u2 := theta.Union(A2, B2)
	if !reflect.DeepEqual(u1.Entries(), u2.Entries()) {
		t.Fatal("union after deserialization differs")
	}
	if u1.Estimate() != u2.Estimate() {
		t.Fatalf("union estimate after deserialize: %v vs %v", u2.Estimate(), u1.Estimate())
	}
}
