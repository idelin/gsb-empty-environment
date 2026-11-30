package openpgp

import (
	"bytes"
	"errors"
	"fmt"
	"testing"
)

func TestDecodeNewPacketLengthForms(t *testing.T) {
	for _, size := range []int{0, 1, 191, 192, 500, 8383, 8384, 20000} {
		t.Run(fmt.Sprintf("len_%d", size), func(t *testing.T) {
			body := bytes.Repeat([]byte{0x42}, size)
			raw := newPacket(TagLiteralData, body)
			packets, err := DecodePackets(raw)
			if err != nil {
				t.Fatalf("DecodePackets: %v", err)
			}
			if len(packets) != 1 {
				t.Fatalf("got %d packets", len(packets))
			}
			if packets[0].Header.Format != NewPacketHeader || packets[0].Header.Tag != TagLiteralData {
				t.Fatalf("unexpected header: %+v", packets[0].Header)
			}
			if packets[0].Header.Length != size || !bytes.Equal(packets[0].Body, body) {
				t.Fatalf("decoded length/body mismatch: %d", packets[0].Header.Length)
			}
			if !bytes.Equal(packets[0].Raw, raw) {
				t.Fatal("raw packet bytes changed")
			}
		})
	}
}

func TestDecodeOldPacketLengthForms(t *testing.T) {
	for _, tc := range []struct {
		name       string
		lengthType byte
		size       int
	}{
		{name: "one_octet", lengthType: 0, size: 17},
		{name: "two_octet", lengthType: 1, size: 300},
		{name: "four_octet", lengthType: 2, size: 70000},
	} {
		t.Run(tc.name, func(t *testing.T) {
			body := bytes.Repeat([]byte{0x55}, tc.size)
			raw := oldPacket(TagPublicKey, tc.lengthType, body)
			packets, err := DecodePackets(raw)
			if err != nil {
				t.Fatalf("DecodePackets: %v", err)
			}
			if len(packets) != 1 || packets[0].Header.Format != OldPacketHeader {
				t.Fatalf("unexpected packets: %+v", packets)
			}
			if packets[0].Header.Length != tc.size || !bytes.Equal(packets[0].Body, body) {
				t.Fatalf("decoded length/body mismatch: %d", packets[0].Header.Length)
			}
		})
	}
}

func TestDecodePartialBodyLengths(t *testing.T) {
	raw := []byte{
		0xc0 | byte(TagLiteralData),
		0xe2, 1, 2, 3, 4,
		0xe2, 5, 6, 7, 8,
		0x02, 9, 10,
	}
	packets, err := DecodePackets(raw)
	if err != nil {
		t.Fatalf("DecodePackets: %v", err)
	}
	if len(packets) != 1 {
		t.Fatalf("got %d packets", len(packets))
	}
	if !packets[0].Header.Partial {
		t.Fatal("partial flag is not set")
	}
	if packets[0].Header.Length != 10 || !bytes.Equal(packets[0].Body, []byte{1, 2, 3, 4, 5, 6, 7, 8, 9, 10}) {
		t.Fatalf("wrong reconstructed body: %v", packets[0].Body)
	}
}

func TestDecodeRejectsInvalidFraming(t *testing.T) {
	tests := []struct {
		name string
		data []byte
		is   error
	}{
		{
			name: "truncated_new_body",
			data: []byte{0xc0 | byte(TagLiteralData), 10, 1, 2},
			is:   ErrTruncatedPacket,
		},
		{
			name: "truncated_partial_without_final_chunk",
			data: []byte{0xc0 | byte(TagLiteralData), 0xe2, 1, 2, 3, 4},
			is:   ErrTruncatedPacket,
		},
		{
			name: "old_indeterminate_length",
			data: []byte{0x80 | byte(TagSignature)<<2 | 3},
			is:   ErrMalformedPacket,
		},
		{
			name: "reserved_tag",
			data: []byte{0xc0, 0},
			is:   ErrMalformedPacket,
		},
		{
			name: "not_a_header",
			data: []byte{0x00},
			is:   ErrMalformedPacket,
		},
	}
	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			_, err := DecodePackets(tc.data)
			if !errors.Is(err, tc.is) {
				t.Fatalf("error = %v, want errors.Is(%v)", err, tc.is)
			}
		})
	}
}

func oldPacket(tag PacketTag, lengthType byte, body []byte) []byte {
	header := []byte{0x80 | byte(tag)<<2 | lengthType}
	switch lengthType {
	case 0:
		header = append(header, byte(len(body)))
	case 1:
		header = appendUint16(header, uint16(len(body)))
	case 2:
		header = appendUint32(header, uint32(len(body)))
	default:
		panic("unsupported old length type")
	}
	return append(header, body...)
}
