package pcepsec

import (
	"encoding/binary"
	"strings"
	"testing"
)

func TestDecodeFrameValidMessage(t *testing.T) {
	frame := testFrame(t, MsgOpen, testOpenObject(t, CapabilityFlagU|CapabilityFlagI))
	message, err := DecodeFrame(frame)
	if err != nil {
		t.Fatalf("DecodeFrame failed: %v", err)
	}
	if message.Type != MsgOpen {
		t.Fatalf("message type = %v, want Open", message.Type)
	}
	if len(message.Objects) != 1 || message.Objects[0].Class != ClassOpen {
		t.Fatalf("unexpected objects: %+v", message.Objects)
	}
	capabilities, err := ParseOpenCapabilities(message.Objects[0])
	if err != nil {
		t.Fatalf("ParseOpenCapabilities failed: %v", err)
	}
	if !capabilities.Stateful || !capabilities.Update || !capabilities.Initiate {
		t.Fatalf("unexpected capabilities: %+v", capabilities)
	}
}

func TestDecodeFrameRejectsMalformedCommonHeader(t *testing.T) {
	valid := testFrame(t, MsgKeepalive)

	tests := []struct {
		name   string
		mutate func([]byte) []byte
	}{
		{
			name: "wrong version",
			mutate: func(frame []byte) []byte {
				frame[0] = 0x00
				return frame
			},
		},
		{
			name: "nonzero flags",
			mutate: func(frame []byte) []byte {
				frame[0] = 0x21
				return frame
			},
		},
		{
			name: "unsupported message type",
			mutate: func(frame []byte) []byte {
				frame[1] = 8
				return frame
			},
		},
		{
			name: "length mismatch",
			mutate: func(frame []byte) []byte {
				binary.BigEndian.PutUint16(frame[2:4], 8)
				return frame
			},
		},
		{
			name: "non multiple of four",
			mutate: func(frame []byte) []byte {
				frame = append(frame, 0)
				binary.BigEndian.PutUint16(frame[2:4], uint16(len(frame)))
				return frame
			},
		},
	}

	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			if _, err := DecodeFrame(test.mutate(append([]byte(nil), valid...))); err == nil {
				t.Fatal("expected malformed header to be rejected")
			}
		})
	}
}

func TestDecodeFrameRejectsMalformedObjectHeader(t *testing.T) {
	tests := []struct {
		name   string
		object func() []byte
	}{
		{
			name: "reserved bits",
			object: func() []byte {
				object := testObject(t, ClassOpen, TypeDefault, true, false, make([]byte, 4))
				object[1] |= 0x0c
				return object
			},
		},
		{
			name: "both P and I",
			object: func() []byte {
				return testObject(t, ClassOpen, TypeDefault, true, true, make([]byte, 4))
			},
		},
		{
			name: "object length too small",
			object: func() []byte {
				object := testObject(t, ClassOpen, TypeDefault, true, false, make([]byte, 4))
				binary.BigEndian.PutUint16(object[2:4], 3)
				return object
			},
		},
		{
			name: "object length not aligned",
			object: func() []byte {
				object := testObject(t, ClassOpen, TypeDefault, true, false, make([]byte, 4))
				binary.BigEndian.PutUint16(object[2:4], 7)
				return object
			},
		},
		{
			name: "object overruns frame",
			object: func() []byte {
				object := testObject(t, ClassOpen, TypeDefault, true, false, make([]byte, 4))
				binary.BigEndian.PutUint16(object[2:4], 16)
				return object
			},
		},
	}

	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			frame := testFrame(t, MsgOpen, test.object())
			if _, err := DecodeFrame(frame); err == nil {
				t.Fatal("expected malformed object to be rejected")
			}
		})
	}
}

func TestDecodeFrameP1UnknownObjectReturnsPCErr(t *testing.T) {
	frame := testFrame(t, MsgPCUpd,
		testObject(t, 250, TypeDefault, true, false, nil),
		testSRPObject(t, 7),
		testLSPObject(t, 42, true, ""),
	)
	_, err := DecodeFrame(frame)
	pcepErr, ok := AsPCEPError(err)
	if !ok {
		t.Fatalf("expected PCEPError, got %v", err)
	}
	if pcepErr.ErrorType != ErrorTypeUnknownObject ||
		pcepErr.ErrorValue != ErrorValueUnknownObjectClass {
		t.Fatalf("unexpected PCErr code %d/%d", pcepErr.ErrorType, pcepErr.ErrorValue)
	}
}

func TestDecodeFrameP1UnsupportedObjectTypeReturnsPCErr(t *testing.T) {
	frame := testFrame(t, MsgPCUpd,
		testObject(t, ClassERO, 9, true, false, nil),
		testSRPObject(t, 7),
		testLSPObject(t, 42, true, ""),
	)
	_, err := DecodeFrame(frame)
	pcepErr, ok := AsPCEPError(err)
	if !ok {
		t.Fatalf("expected PCEPError, got %v", err)
	}
	if pcepErr.ErrorType != ErrorTypeUnknownObject ||
		pcepErr.ErrorValue != ErrorValueUnknownObjectType {
		t.Fatalf("Error-Type/Value = %d/%d, want %d/%d",
			pcepErr.ErrorType, pcepErr.ErrorValue,
			ErrorTypeUnknownObject, ErrorValueUnknownObjectType)
	}
}

func TestDecodeFrameIgnoresUnknownObjectWithP0(t *testing.T) {
	frame := testFrame(t, MsgKeepalive,
		testObject(t, 250, TypeDefault, false, false, nil),
	)
	message, err := DecodeFrame(frame)
	if err != nil {
		t.Fatalf("P=0 unknown object must be ignorable: %v", err)
	}
	if len(message.Objects) != 1 {
		t.Fatalf("decoded object count = %d, want 1", len(message.Objects))
	}
}

func TestDecodeFrameRejectsObjectWithIOnlyWhenMalformed(t *testing.T) {
	// I=1 on a known object is legal and remains available to the state
	// machine, which treats it as ignored.
	frame := testFrame(t, MsgPCUpd,
		testObject(t, ClassSRP, TypeDefault, false, true, make([]byte, 8)),
		testLSPObject(t, 42, true, ""),
	)
	message, err := DecodeFrame(frame)
	if err != nil {
		t.Fatalf("I=1 object should decode: %v", err)
	}
	if !message.Objects[0].Ignore {
		t.Fatal("I bit was not retained")
	}
}

func TestParseLSPRejectsTruncatedSymbolicNameTLV(t *testing.T) {
	body := make([]byte, 4)
	body = append(body, 0, 17, 0, 8) // TLV claims 8 bytes, present only header
	frame := testFrame(t, MsgPCRpt,
		testObject(t, ClassLSP, TypeDefault, true, false, body),
	)
	message, err := DecodeFrame(frame)
	if err != nil {
		t.Fatalf("frame itself is well formed: %v", err)
	}
	if _, err := ParseLSP(message.Objects[0]); err == nil {
		t.Fatal("expected truncated TLV to be rejected")
	} else if !strings.Contains(err.Error(), "overruns") {
		t.Fatalf("unexpected error: %v", err)
	}
}
