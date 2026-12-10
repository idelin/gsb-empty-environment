package sbe_test

import (
	"bytes"
	"testing"

	"formal.local/w10b3-2a083e87ec/sbe"
)

func marketGroupFixture(b *testing.B, messages int) (*sbe.Schema, []byte) {
	b.Helper()
	schema := sbe.NewSchema(9, "MarketGroup", 1)
	group := &sbe.Group{
		ID:   200,
		Name: "MdEntries",
		Fields: []sbe.Field{
			{ID: 201, Name: "entryType", Type: &sbe.Type{Name: "uint8", Kind: sbe.KindUint8}},
			{ID: 202, Name: "price", Type: &sbe.Type{Name: "int64", Kind: sbe.KindInt64}},
			{ID: 203, Name: "size", Type: &sbe.Type{Name: "uint32", Kind: sbe.KindUint32}},
			{ID: 204, Name: "flags", Type: &sbe.Type{Name: "uint16", Kind: sbe.KindUint16}},
			{ID: 205, Name: "sequence", Type: &sbe.Type{Name: "uint64", Kind: sbe.KindUint64}},
		},
	}
	message := &sbe.Message{
		ID:   1001,
		Name: "MarketGroup",
		Fields: []sbe.Field{
			{ID: 1, Name: "seq", Type: &sbe.Type{Name: "uint64", Kind: sbe.KindUint64}},
			{ID: 2, Name: "price", Type: &sbe.Type{Name: "int64", Kind: sbe.KindInt64}},
			{ID: 3, Name: "quantity", Type: &sbe.Type{Name: "uint32", Kind: sbe.KindUint32}},
			{ID: 4, Name: "flags", Type: &sbe.Type{Name: "uint8", Kind: sbe.KindUint8}},
			{ID: 5, Name: "status", Type: &sbe.Type{Name: "uint8", Kind: sbe.KindUint8}},
			{ID: 6, Name: "timestamp", Type: &sbe.Type{Name: "uint64", Kind: sbe.KindUint64}},
		},
		Groups: []*sbe.Group{group},
	}
	if err := schema.AddMessage(message); err != nil {
		b.Fatal(err)
	}

	var single bytes.Buffer
	rootLength := 8 + 8 + 4 + 1 + 1 + 8
	entryLength := 1 + 8 + 4 + 2 + 8
	entryCount := 16
	putFrame(&single, uint16(rootLength), 1001, 9, 1)
	putU64(&single, 1)
	putI64(&single, -100)
	putU32(&single, 5000)
	putU8(&single, 1)
	putU8(&single, 2)
	putU64(&single, 123456789)
	putU16(&single, uint16(entryLength))
	putU16(&single, uint16(entryCount))
	for index := 0; index < entryCount; index++ {
		putU8(&single, uint8(index%4))
		putI64(&single, int64(1000+index))
		putU32(&single, uint32(100+index))
		putU16(&single, uint16(index*7))
		putU64(&single, uint64(9000+index))
	}
	return schema, bytes.Repeat(single.Bytes(), messages)
}

func BenchmarkDecodeMarketGroupsNoPaths(b *testing.B) {
	schema, data := marketGroupFixture(b, 20000)
	handler := nopHandler{}
	b.SetBytes(int64(len(data)))
	b.ReportAllocs()
	b.ResetTimer()
	for iteration := 0; iteration < b.N; iteration++ {
		if err := sbe.Decode(bytes.NewReader(data), schema, handler); err != nil {
			b.Fatal(err)
		}
	}
}

func BenchmarkDecodeMarketGroupsPaths(b *testing.B) {
	schema, data := marketGroupFixture(b, 20000)
	handler := nopHandler{}
	b.SetBytes(int64(len(data)))
	b.ReportAllocs()
	b.ResetTimer()
	for iteration := 0; iteration < b.N; iteration++ {
		if err := sbe.Decode(bytes.NewReader(data), schema, handler, sbe.WithPaths(true)); err != nil {
			b.Fatal(err)
		}
	}
}
