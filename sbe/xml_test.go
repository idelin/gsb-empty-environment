package sbe_test

import (
	"bytes"
	"os"
	"path/filepath"
	"reflect"
	"testing"

	"formal.local/w10b3-2a083e87ec/sbe"
)

func TestParseSchemaXMLAndDecode(t *testing.T) {
	xmlBytes, err := os.ReadFile(filepath.Join("testdata", "market.xml"))
	if err != nil {
		t.Fatal(err)
	}
	schema, err := sbe.ParseSchemaXML(xmlBytes)
	if err != nil {
		t.Fatalf("ParseSchemaXML: %v", err)
	}
	if schema.ID != 42 || schema.Version != 1 {
		t.Fatalf("unexpected schema identity: %d version %d", schema.ID, schema.Version)
	}
	message := schema.Messages[1001]
	if message == nil {
		t.Fatal("XML message 1001 not registered")
	}
	if message.RootLength != 25 {
		t.Fatalf("root length = %d, expected 25", message.RootLength)
	}
	if len(message.Groups) != 1 || message.Groups[0].BaseLength != 15 {
		group := message.Groups[0]
		t.Fatalf("unexpected entries layout: count=%d base=%d fields=%d childCount=%d dataCount=%d kinds=%s/%s",
			len(message.Groups), group.BaseLength, len(group.Fields), len(group.Groups), len(group.Data),
			group.BlockLengthKind, group.CountKind)
	}
	if len(message.Groups[0].Groups) != 1 || message.Groups[0].Groups[0].BaseLength != 2 {
		t.Fatalf("unexpected legs layout: %#v", message.Groups[0].Groups)
	}

	var stream bytes.Buffer
	rootBlockLength := uint16(25)
	putFrame(&stream, rootBlockLength, 1001, 42, 1)
	putU64(&stream, 77)
	putI64(&stream, -88)
	stream.WriteByte(0b00000011) // Bid | Ask
	putI32(&stream, 123)         // maybeRate present
	stream.WriteString("XNAS")

	entryBlockLength := uint16(15)
	putU16(&stream, entryBlockLength)
	putU16(&stream, 1)
	putU8(&stream, 1)
	putI64(&stream, 12345)
	putU32(&stream, 678)
	putU16(&stream, 0x0001) // tags Bid

	putU16(&stream, 2) // Legs block
	putU16(&stream, 1)
	putU16(&stream, 31)

	putVarBytes(&stream, []byte("XML"))
	putVarBytes(&stream, []byte("schema-ok"))

	recorder := &recordingHandler{}
	if err := sbe.Decode(bytes.NewReader(stream.Bytes()), schema, recorder, sbe.WithPaths(true)); err != nil {
		t.Fatalf("decode XML schema: %v", err)
	}
	events := recorder.events

	seq, ok := findField(events, "XmlMarket.seq")
	if !ok || seq.U64 != 77 || seq.Offset != 8 {
		t.Fatalf("unexpected XML seq: %#v", seq)
	}
	flags, ok := findField(events, "XmlMarket.flags")
	if !ok || !reflect.DeepEqual(flags.Bits, []string{"Bid", "Ask"}) || flags.Offset != 24 {
		t.Fatalf("unexpected XML flags: %#v", flags)
	}
	rate, ok := findField(events, "XmlMarket.maybeRate")
	if !ok || rate.Null || rate.Int64() != 123 || rate.Offset != 25 {
		t.Fatalf("unexpected XML optional field: %#v", rate)
	}
	venue, ok := findField(events, "XmlMarket.venue")
	if !ok || string(venue.Bytes) != "XNAS" || venue.Offset != 29 {
		t.Fatalf("unexpected XML venue: %#v", venue)
	}
	legID, ok := findField(events, "XmlMarket.Entries[0].Legs[0].legID")
	if !ok || legID.U64 != 31 {
		t.Fatalf("unexpected nested XML leg: %#v", legID)
	}
	symbol, ok := findVar(events, "XmlMarket.Entries[0].symbol")
	if !ok || string(symbol.Data) != "XML" {
		t.Fatalf("unexpected XML symbol: %#v", symbol)
	}
	note, ok := findVar(events, "XmlMarket.marketNote")
	if !ok || string(note.Data) != "schema-ok" {
		t.Fatalf("unexpected XML note: %#v", note)
	}
}
