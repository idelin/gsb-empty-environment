package pac

import (
	"encoding/binary"
	"fmt"
	"time"
)

// ClientInfo is the decoded PAC_CLIENT_INFO buffer (type 10, [MS-PAC] 2.7).
// Per [MS-KILE] 3.3.5.6.4.2, ClientId is the initial TGT authentication time
// and Name is set to the ticket cname.
type ClientInfo struct {
	// ClientID is the raw FILETIME value.
	ClientID uint64
	// ClientTime is ClientID converted to UTC.
	ClientTime time.Time
	// NameLength is the Name field length in bytes.
	NameLength uint16
	// Name is the UTF-16LE client account name (the ticket cname).
	Name string
}

// DecodeClientInfo parses a PAC_CLIENT_INFO payload:
// FILETIME ClientId (8) + USHORT NameLength (2) + WCHAR Name[NameLength].
func DecodeClientInfo(data []byte) (*ClientInfo, error) {
	if len(data) < 10 {
		return nil, fmt.Errorf("%w: buffer needs at least 10 bytes, got %d", ErrClientInfo, len(data))
	}
	info := &ClientInfo{
		ClientID:   binary.LittleEndian.Uint64(data[0:8]),
		NameLength: binary.LittleEndian.Uint16(data[8:10]),
	}
	nameBytes := data[10:]
	if int(info.NameLength) > len(nameBytes) {
		return nil, fmt.Errorf("%w: NameLength=%d exceeds available %d bytes",
			ErrClientInfo, info.NameLength, len(nameBytes))
	}
	info.Name = decodeUTF16LE(nameBytes[:info.NameLength])
	info.ClientTime = FiletimeToTime(info.ClientID)
	return info, nil
}

// AttributesInfo is the decoded PAC_ATTRIBUTES_INFO buffer (type 16,
// [MS-PAC] 2.17): ULONG FlagsLength (in bits) followed by Flags ULONG words.
type AttributesInfo struct {
	// FlagsLength is the declared flag width in bits.
	FlagsLength uint32
	// Flags are the little-endian ULONG flag words.
	Flags []uint32
}

// DecodeAttributesInfo parses a PAC_ATTRIBUTES_INFO payload with bounds checks.
func DecodeAttributesInfo(data []byte) (*AttributesInfo, error) {
	if len(data) < 4 {
		return nil, fmt.Errorf("%w: buffer needs at least 4 bytes, got %d", ErrAttributes, len(data))
	}
	flagsLength := binary.LittleEndian.Uint32(data[0:4])
	wordCount := (flagsLength + 31) / 32
	needed := 4 + int(wordCount)*4
	if needed > len(data) {
		return nil, fmt.Errorf("%w: FlagsLength=%d bits requires %d bytes, buffer is %d",
			ErrAttributes, flagsLength, needed, len(data))
	}
	info := &AttributesInfo{FlagsLength: flagsLength, Flags: make([]uint32, wordCount)}
	for i := uint32(0); i < wordCount; i++ {
		p := 4 + int(i)*4
		info.Flags[i] = binary.LittleEndian.Uint32(data[p : p+4])
	}
	return info, nil
}

// SignatureData is the decoded PAC_SIGNATURE_DATA structure ([MS-PAC] 2.8):
// ULONG SignatureType followed by the raw Signature tag bytes.
type SignatureData struct {
	Type      uint32
	Signature []byte
}

// DecodeSignatureData parses and validates the tag length for the supported
// checksum types.
func DecodeSignatureData(data []byte) (*SignatureData, error) {
	if len(data) < 4 {
		return nil, fmt.Errorf("%w: SignatureType header truncated", ErrBadSignature)
	}
	signatureType := binary.LittleEndian.Uint32(data[0:4])
	signature := data[4:]
	switch signatureType {
	case SigTypeHMACSHA196AES128, SigTypeHMACSHA196AES256:
		if len(signature) != sigTagSize96 {
			return nil, fmt.Errorf("%w: type 0x%08x expects a %d-byte HMAC-SHA1-96 tag, got %d",
				ErrBadSignature, signatureType, sigTagSize96, len(signature))
		}
	case SigTypeHMACMD5RC4:
		if len(signature) != sigTagSizeMD5 {
			return nil, fmt.Errorf("%w: type 0x%08x expects a %d-byte HMAC-MD5 tag, got %d",
				ErrBadSignature, signatureType, sigTagSizeMD5, len(signature))
		}
	default:
		return nil, fmt.Errorf("%w: SignatureType 0x%08x is not supported", ErrUnsupportedSig, signatureType)
	}
	return &SignatureData{Type: signatureType, Signature: signature}, nil
}
