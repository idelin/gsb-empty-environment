package tftpsec

import (
	"bytes"
	"errors"
	"testing"
)

func TestOpcodeConstants(t *testing.T) {
	cases := map[uint16]string{
		OpRRQ: "RRQ", OpWRQ: "WRQ", OpDATA: "DATA",
		OpACK: "ACK", OpERROR: "ERROR", OpOACK: "OACK",
	}
	want := map[uint16]string{1: "RRQ", 2: "WRQ", 3: "DATA", 4: "ACK", 5: "ERROR", 6: "OACK"}
	for op, name := range cases {
		if OpcodeName(op) != name {
			t.Errorf("OpcodeName(%d) = %q, want %q", op, OpcodeName(op), name)
		}
		if want[op] != name {
			t.Errorf("opcode value %d mismatch", op)
		}
	}
}

func TestPacketRoundTripAllOpcodes(t *testing.T) {
	tests := []struct {
		name string
		pkt  *Packet
	}{
		{
			name: "RRQ with all options",
			pkt: &Packet{
				Opcode:   OpRRQ,
				Filename: "firmware/v2.3.bin",
				Mode:     ModeOctet,
				Options: []Option{
					{Key: "blksize", Value: "1024"},
					{Key: "tsize", Value: "123456"},
					{Key: "timeout", Value: "10"},
					{Key: "windowsize", Value: "4"},
				},
			},
		},
		{
			name: "WRQ netascii uppercase mode",
			pkt:  &Packet{Opcode: OpWRQ, Filename: "cfg.txt", Mode: "NETASCII"},
		},
		{
			name: "DATA with binary payload",
			pkt:  &Packet{Opcode: OpDATA, Block: 42, Data: []byte{0x00, 0x01, 0xfe, 0xff, 'A'}},
		},
		{
			name: "ACK max block",
			pkt:  &Packet{Opcode: OpACK, Block: 65535},
		},
		{
			name: "ERROR unknown TID",
			pkt:  &Packet{Opcode: OpERROR, ErrCode: ErrCodeUnknownTID, ErrMessage: "Unknown transfer ID"},
		},
		{
			name: "OACK negotiation",
			pkt: &Packet{Opcode: OpOACK, Options: []Option{
				{Key: "blksize", Value: "1428"},
				{Key: "windowsize", Value: "8"},
				{Key: "timeout", Value: "5"},
			}},
		},
		{
			name: "empty DATA terminator",
			pkt:  &Packet{Opcode: OpDATA, Block: 7, Data: []byte{}},
		},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			raw, err := Encode(tc.pkt)
			if err != nil {
				t.Fatalf("Encode: %v", err)
			}
			got, err := Parse(raw)
			if err != nil {
				t.Fatalf("Parse round-trip: %v\nraw=% x", err, raw)
			}
			if got.Opcode != tc.pkt.Opcode {
				t.Errorf("opcode = %d, want %d", got.Opcode, tc.pkt.Opcode)
			}
			switch tc.pkt.Opcode {
			case OpRRQ, OpWRQ:
				if got.Filename != tc.pkt.Filename {
					t.Errorf("filename = %q, want %q", got.Filename, tc.pkt.Filename)
				}
				wantMode := toLowerASCII(tc.pkt.Mode)
				if got.Mode != wantMode {
					t.Errorf("mode = %q, want %q", got.Mode, wantMode)
				}
				if len(got.Options) != len(tc.pkt.Options) {
					t.Fatalf("options count = %d, want %d", len(got.Options), len(tc.pkt.Options))
				}
				for i, opt := range tc.pkt.Options {
					if got.Options[i].Key != opt.Key || got.Options[i].Value != opt.Value {
						t.Errorf("option[%d] = %+v, want %+v", i, got.Options[i], opt)
					}
				}
				// Re-encoding the parsed, normalized packet must be canonical.
				raw2, err := Encode(got)
				if err != nil {
					t.Fatalf("re-Encode: %v", err)
				}
				if !bytes.Equal(raw2, raw) {
					t.Errorf("canonical re-encode mismatch\nraw1=% x\nraw2=% x", raw, raw2)
				}
			case OpDATA:
				if got.Block != tc.pkt.Block {
					t.Errorf("block = %d, want %d", got.Block, tc.pkt.Block)
				}
				if !bytes.Equal(got.Data, tc.pkt.Data) {
					t.Errorf("data = % x, want % x", got.Data, tc.pkt.Data)
				}
			case OpACK:
				if got.Block != tc.pkt.Block {
					t.Errorf("block = %d, want %d", got.Block, tc.pkt.Block)
				}
			case OpERROR:
				if got.ErrCode != tc.pkt.ErrCode || got.ErrMessage != tc.pkt.ErrMessage {
					t.Errorf("ERROR = (%d,%q), want (%d,%q)", got.ErrCode, got.ErrMessage, tc.pkt.ErrCode, tc.pkt.ErrMessage)
				}
			case OpOACK:
				if len(got.Options) != len(tc.pkt.Options) {
					t.Fatalf("oack options = %+v", got.Options)
				}
			}
		})
	}
}

func TestParseStrictFramingRejects(t *testing.T) {
	mustRaw := func(parts ...[]byte) []byte {
		var out []byte
		for _, p := range parts {
			out = append(out, p...)
		}
		return out
	}
	cstr := func(s string) []byte { return append([]byte(s), 0) }

	tests := []struct {
		name string
		raw  []byte
	}{
		{"empty datagram", nil},
		{"one byte", []byte{0x00}},
		{"unknown opcode", []byte{0xff, 0xff, 0x00}},
		{"RRQ filename without NUL", mustRaw([]byte{0x00, byte(OpRRQ)}, []byte("firmware.bin"))},
		{"RRQ missing mode NUL", mustRaw([]byte{0x00, byte(OpRRQ)}, cstr("f.bin"), []byte("octet"))},
		{"RRQ bad mode", mustRaw([]byte{0x00, byte(OpRRQ)}, cstr("f.bin"), cstr("ftp"))},
		{"RRQ empty mode", mustRaw([]byte{0x00, byte(OpRRQ)}, cstr("f.bin"), cstr(""))},
		{"RRQ option dangling key", mustRaw(
			[]byte{0x00, byte(OpRRQ)}, cstr("f.bin"), cstr("octet"),
			cstr("blksize"), cstr("1024"), cstr("trailing"))},
		{"RRQ option value missing NUL", mustRaw(
			[]byte{0x00, byte(OpRRQ)}, cstr("f.bin"), cstr("octet"),
			cstr("blksize"), []byte("1024"))},
		{"RRQ trailing NUL garbage", mustRaw(
			[]byte{0x00, byte(OpRRQ)}, cstr("f.bin"), cstr("octet"),
			cstr("blksize"), cstr("1024"), []byte{0x00})},
		{"DATA truncated header", []byte{0x00, byte(OpDATA), 0x00}},
		{"ACK too short", []byte{0x00, byte(OpACK)}},
		{"ACK trailing bytes", []byte{0x00, byte(OpACK), 0x00, 0x01, 0x00}},
		{"ERROR message without NUL", mustRaw([]byte{0x00, byte(OpERROR)}, []byte{0x00, 0x05}, []byte("boom"))},
		{"ERROR trailing after NUL", mustRaw(
			[]byte{0x00, byte(OpERROR)}, []byte{0x00, 0x05}, cstr("boom"), []byte("x"))},
		{"OACK odd pairs", mustRaw([]byte{0x00, byte(OpOACK)}, cstr("blksize"), cstr("1024"), cstr("tsize"))},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			_, err := Parse(tc.raw)
			if err == nil {
				t.Fatalf("Parse accepted malformed datagram % x", tc.raw)
			}
			we := AsWireError(err)
			if we == nil {
				t.Fatalf("expected *WireError, got %T: %v", err, err)
			}
			if we.Code != ErrCodeIllegalOperation {
				t.Errorf("suggested code = %d, want %d", we.Code, ErrCodeIllegalOperation)
			}
		})
	}
}

func TestEncodeRejectsInvalidPackets(t *testing.T) {
	if _, err := Encode(nil); err == nil {
		t.Error("Encode(nil) must fail")
	}
	if _, err := Encode(&Packet{Opcode: OpRRQ, Filename: "", Mode: ModeOctet}); err == nil {
		t.Error("RRQ with empty filename must fail")
	}
	if _, err := Encode(&Packet{Opcode: OpRRQ, Filename: "f", Mode: "sftp"}); err == nil {
		t.Error("RRQ with bad mode must fail")
	}
	if _, err := Encode(&Packet{Opcode: OpRRQ, Filename: "a\x00b", Mode: ModeOctet}); err == nil {
		t.Error("filename containing NUL must fail encoding")
	}
	if _, err := Encode(&Packet{Opcode: 99}); err == nil {
		t.Error("unknown opcode must fail encoding")
	}
}

func TestWireErrorUnwrap(t *testing.T) {
	err := wireError(ErrCodeUnknownTID, "x")
	var we *WireError
	if !errors.As(err, &we) {
		t.Fatal("errors.As failed")
	}
	if we.Code != ErrCodeUnknownTID {
		t.Fatalf("code = %d", we.Code)
	}
}
