package sbe_test

import (
	"bytes"
	"testing"

	"formal.local/w10b3-2a083e87ec/sbe"
)

type nopHandler struct {
	sbe.BaseHandler
}

func BenchmarkDecodeRichStream(b *testing.B) {
	fixture := newFixture(b)
	data := bytes.Repeat(fixture.stream, 4000)
	handler := nopHandler{}

	b.SetBytes(int64(len(data)))
	b.ReportAllocs()
	b.ResetTimer()
	for iteration := 0; iteration < b.N; iteration++ {
		if err := sbe.Decode(bytes.NewReader(data), fixture.schema, handler); err != nil {
			b.Fatal(err)
		}
	}
}

func BenchmarkDecodeRichChunked4KiB(b *testing.B) {
	fixture := newFixture(b)
	data := bytes.Repeat(fixture.stream, 4000)
	handler := nopHandler{}

	b.SetBytes(int64(len(data)))
	b.ReportAllocs()
	b.ResetTimer()
	for iteration := 0; iteration < b.N; iteration++ {
		reader := &chunkReader{data: data, size: 4096}
		if err := sbe.Decode(reader, fixture.schema, handler); err != nil {
			b.Fatal(err)
		}
	}
}

func BenchmarkDecodeRichNoPaths(b *testing.B) {
	fixture := newFixture(b)
	data := bytes.Repeat(fixture.stream, 4000)
	handler := nopHandler{}

	b.SetBytes(int64(len(data)))
	b.ReportAllocs()
	b.ResetTimer()
	for iteration := 0; iteration < b.N; iteration++ {
		if err := sbe.Decode(bytes.NewReader(data), fixture.schema, handler, sbe.WithPaths(false)); err != nil {
			b.Fatal(err)
		}
	}
}

func BenchmarkDecodeSimpleNoPaths(b *testing.B) {
	schema := sbe.NewSchema(7, "Simple", 1)
	message := &sbe.Message{
		ID:   1,
		Name: "Simple",
		Fields: []sbe.Field{
			{ID: 1, Name: "a", Type: &sbe.Type{Name: "uint64", Kind: sbe.KindUint64}},
			{ID: 2, Name: "b", Type: &sbe.Type{Name: "uint64", Kind: sbe.KindUint64}},
			{ID: 3, Name: "c", Type: &sbe.Type{Name: "uint32", Kind: sbe.KindUint32}},
			{ID: 4, Name: "d", Type: &sbe.Type{Name: "uint32", Kind: sbe.KindUint32}},
		},
	}
	if err := schema.AddMessage(message); err != nil {
		b.Fatal(err)
	}

	var single bytes.Buffer
	putFrame(&single, 24, 1, 7, 1)
	putU64(&single, 1)
	putU64(&single, 2)
	putU32(&single, 3)
	putU32(&single, 4)
	data := bytes.Repeat(single.Bytes(), 200000)
	handler := nopHandler{}

	b.SetBytes(int64(len(data)))
	b.ReportAllocs()
	b.ResetTimer()
	for iteration := 0; iteration < b.N; iteration++ {
		if err := sbe.Decode(bytes.NewReader(data), schema, handler, sbe.WithPaths(false)); err != nil {
			b.Fatal(err)
		}
	}
}

func BenchmarkStreamPush4KiB(b *testing.B) {
	fixture := newFixture(b)
	data := bytes.Repeat(fixture.stream, 4000)
	handler := nopHandler{}

	b.SetBytes(int64(len(data)))
	b.ReportAllocs()
	b.ResetTimer()
	for iteration := 0; iteration < b.N; iteration++ {
		parser, err := sbe.NewStream(fixture.schema, handler)
		if err != nil {
			b.Fatal(err)
		}
		for offset := 0; offset < len(data); offset += 4096 {
			end := offset + 4096
			if end > len(data) {
				end = len(data)
			}
			if _, err := parser.Feed(data[offset:end]); err != nil {
				b.Fatal(err)
			}
		}
		if err := parser.Close(); err != nil {
			b.Fatal(err)
		}
	}
}
