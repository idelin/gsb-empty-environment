package chm

import (
	"math/rand"
	"testing"
)

// TestInspectRandomInputsNoPanic hammers the parser with arbitrary and
// marker-primed byte streams to guarantee malformed input always yields a
// structured report (never a panic or hang).
func TestInspectRandomInputsNoPanic(t *testing.T) {
	rng := rand.New(rand.NewSource(20261203))
	for iter := 0; iter < 1000; iter++ {
		n := rng.Intn(8192)
		data := make([]byte, n)
		if _, err := rng.Read(data); err != nil {
			t.Fatal(err)
		}
		switch iter % 5 {
		case 0:
			if n >= 4 {
				copy(data, "ITSF")
			}
		case 1:
			if n >= 96 {
				copy(data[0:4], "ITSF")
				putU32(data, offItsfVersion, 3)
				putU32(data, offItsfHeaderLength, 96)
				putU64(data, offItsfHS0Offset, uint64(rng.Intn(n)))
				putU64(data, offItsfHS1Offset, uint64(rng.Intn(n)))
				putU64(data, offItsfContentOffset, uint64(rng.Intn(n)))
			}
		case 2:
			if n >= 204 {
				copy(data[0:4], "ITSF")
				putU32(data, offItsfVersion, 3)
				putU32(data, offItsfHeaderLength, 96)
				putU64(data, offItsfHS0Offset, 96)
				putU64(data, offItsfHS0Length, 24)
				putU64(data, offItsfHS1Offset, 120)
				putU64(data, offItsfHS1Length, 84)
				putU64(data, offItsfContentOffset, 204)
				copy(data[120:124], "ITSP")
				putU32(data, 120+offItspVersion, 1)
				putU32(data, 120+offItspHeaderLength, 84)
				putU32(data, 120+offItspChunkSize, uint32(512+rng.Intn(4096)))
				putU32(data, 120+offItspNumChunks, uint32(rng.Intn(8)))
			}
		}

		rep, err := InspectChm(data, DefaultPolicy())
		if err != nil || rep == nil {
			t.Fatalf("iter %d: InspectChm returned rep=%v err=%v", iter, rep, err)
		}
		rep2, err := InspectChm(data, ChmPolicy{})
		if err != nil || rep2 == nil {
			t.Fatalf("iter %d zero policy: rep=%v err=%v", iter, rep2, err)
		}
	}
}

// TestEncintRandomWindowsNoPanic exercises the decoder on arbitrary windows.
func TestEncintRandomWindowsNoPanic(t *testing.T) {
	rng := rand.New(rand.NewSource(99))
	for iter := 0; iter < 20000; iter++ {
		b := make([]byte, rng.Intn(24))
		_, _ = rng.Read(b)
		off := rng.Intn(len(b) + 1)
		end := off + rng.Intn(len(b)-off+1)
		if end > len(b) {
			end = len(b)
		}
		_, _, _ = decodeEncint(b, off, end)
	}
}
