package pac_test

import (
	"errors"
	"testing"

	"formal.local/w02-ac3c5e0d6f/pac"
)

func TestDecodeLogonInfo_TruncatedAndGarbage(t *testing.T) {
	if _, err := pac.DecodeLogonInfo([]byte{1, 2, 3}); !errors.Is(err, pac.ErrLogonInfo) {
		t.Fatalf("tiny logon error = %v, want ErrLogonInfo", err)
	}
	good := buildLogonBlob(t, defaultLogonSpec())
	if _, err := pac.DecodeLogonInfo(good[:100]); !errors.Is(err, pac.ErrLogonInfo) {
		t.Fatalf("truncated logon error = %v, want ErrLogonInfo", err)
	}
	// A blob whose inline domain SID declares an impossible count.
	bad := append([]byte(nil), good...)
	// The first SID is the inline LogonDomainId after 160 fixed bytes; its
	// SubAuthorityCount is at offset 161.
	if len(bad) > 161 {
		bad[161] = 255
		if _, err := pac.DecodeLogonInfo(bad); !errors.Is(err, pac.ErrLogonInfo) {
			t.Fatalf("bad SID count error = %v, want ErrLogonInfo", err)
		}
	}
}

func TestDecodeClientInfo_AndAttributes(t *testing.T) {
	if _, err := pac.DecodeClientInfo([]byte{0, 0}); !errors.Is(err, pac.ErrClientInfo) {
		t.Fatalf("short client info error = %v, want ErrClientInfo", err)
	}
	// NameLength claims more bytes than present.
	badClient := make([]byte, 12)
	badClient[8] = 0x10
	if _, err := pac.DecodeClientInfo(badClient); !errors.Is(err, pac.ErrClientInfo) {
		t.Fatalf("overlong NameLength error = %v, want ErrClientInfo", err)
	}

	if _, err := pac.DecodeAttributesInfo([]byte{0, 0}); !errors.Is(err, pac.ErrAttributes) {
		t.Fatalf("short attributes error = %v, want ErrAttributes", err)
	}
	badAttrs := []byte{0x40, 0x00, 0x00, 0x00} // FlagsLength=64 bits -> 8 flag bytes, absent
	if _, err := pac.DecodeAttributesInfo(badAttrs); !errors.Is(err, pac.ErrAttributes) {
		t.Fatalf("attributes length error = %v, want ErrAttributes", err)
	}

	attrs, err := pac.DecodeAttributesInfo([]byte{0x20, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00})
	if err != nil {
		t.Fatalf("valid attributes: %v", err)
	}
	if attrs.FlagsLength != 32 || len(attrs.Flags) != 1 || attrs.Flags[0] != 1 {
		t.Fatalf("decoded attributes = %+v", attrs)
	}
}

func TestDecodeSignatureData_LengthRules(t *testing.T) {
	if _, err := pac.DecodeSignatureData([]byte{3, 0x80, 0, 0}); !errors.Is(err, pac.ErrBadSignature) {
		t.Fatalf("AES type without tag error = %v, want ErrBadSignature", err)
	}
	aes128 := make([]byte, 4+12)
	aes128[0] = 3
	aes128[1] = 0x80
	sig, err := pac.DecodeSignatureData(aes128)
	if err != nil {
		t.Fatalf("valid AES128 signature data: %v", err)
	}
	if sig.Type != pac.SigTypeHMACSHA196AES128 || len(sig.Signature) != 12 {
		t.Fatalf("signature data = %+v", sig)
	}
	if _, err := pac.DecodeSignatureData([]byte{0x76, 0xff, 0xff, 0xff, 0, 0}); !errors.Is(err, pac.ErrBadSignature) {
		t.Fatalf("RC4 type with short tag error = %v, want ErrBadSignature", err)
	}
	if _, err := pac.DecodeSignatureData([]byte{1, 2, 3, 4, 5}); !errors.Is(err, pac.ErrUnsupportedSig) {
		t.Fatalf("unknown sig type error = %v, want ErrUnsupportedSig", err)
	}
}
