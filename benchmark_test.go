package jsonstream_test

import (
	"testing"

	"formal.local/w09-3405b15eb8"
)

var benchmarkDocument = []byte(`{"text":"Hello, 世界! 😀 \u00e9\uD83D\uDE00 end."}`)

func benchmarkCycle(extractor *jsonstream.Extractor, document []byte) error {
	if err := extractor.Feed(document); err != nil {
		return err
	}
	if err := extractor.Close(); err != nil {
		return err
	}
	extractor.Reset()
	return nil
}

func newZeroAllocBenchmarkExtractor(t testing.TB) (*jsonstream.Extractor, *uint64) {
	t.Helper()
	extractor := jsonstream.New()
	var checksum uint64
	err := extractor.OnString("$.text", func(_ []byte, delta []byte) {
		checksum += uint64(delta[0])
	})
	if err != nil {
		t.Fatal(err)
	}
	if err := benchmarkCycle(extractor, benchmarkDocument); err != nil {
		t.Fatal(err)
	}
	return extractor, &checksum
}

func TestStringDispatchHasZeroHeapAllocations(t *testing.T) {
	extractor, checksum := newZeroAllocBenchmarkExtractor(t)

	allocations := testing.AllocsPerRun(200, func() {
		if err := benchmarkCycle(extractor, benchmarkDocument); err != nil {
			t.Fatal(err)
		}
	})
	if allocations != 0 {
		t.Fatalf("steady-state string dispatch allocations = %.2f, want 0", allocations)
	}
	if *checksum == 0 {
		t.Fatal("string callback was not invoked")
	}
}

func BenchmarkStringDispatch(b *testing.B) {
	extractor, checksum := newZeroAllocBenchmarkExtractor(b)
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		if err := benchmarkCycle(extractor, benchmarkDocument); err != nil {
			b.Fatal(err)
		}
	}
	b.StopTimer()
	if *checksum == 0 {
		b.Fatal("string callback was not invoked")
	}
}

func BenchmarkStringDispatchOneByteChunks(b *testing.B) {
	extractor := jsonstream.New()
	var checksum uint64
	if err := extractor.OnString("$.text", func(_ []byte, delta []byte) {
		checksum += uint64(delta[len(delta)-1])
	}); err != nil {
		b.Fatal(err)
	}

	var oneByte [1]byte
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		extractor.Reset()
		for _, value := range benchmarkDocument {
			oneByte[0] = value
			if err := extractor.Feed(oneByte[:]); err != nil {
				b.Fatal(err)
			}
		}
		if err := extractor.Close(); err != nil {
			b.Fatal(err)
		}
	}
	b.StopTimer()
	if checksum == 0 {
		b.Fatal("string callback was not invoked")
	}
}

func BenchmarkLargeStringDispatch(b *testing.B) {
	body := make([]byte, 1<<20)
	for i := range body {
		body[i] = 'a'
	}
	document := make([]byte, 0, len(body)+16)
	document = append(document, `{"text":"`...)
	document = append(document, body...)
	document = append(document, `"}`...)

	extractor := jsonstream.New()
	var runeCount int
	if err := extractor.OnString("$.text", func(_ []byte, _ []byte) {
		runeCount++
	}); err != nil {
		b.Fatal(err)
	}
	if err := benchmarkCycle(extractor, document); err != nil {
		b.Fatal(err)
	}
	if runeCount != len(body) {
		b.Fatalf("rune count = %d, want %d", runeCount, len(body))
	}

	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		if err := benchmarkCycle(extractor, document); err != nil {
			b.Fatal(err)
		}
	}
	b.StopTimer()
}
