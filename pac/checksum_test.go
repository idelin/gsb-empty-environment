package pac_test

import (
	"crypto/hmac"
	"crypto/sha1"
	"encoding/hex"
	"testing"

	"formal.local/w02-ac3c5e0d6f/pac"
)

// TestChecksumHMACSHA196_RFC2202Vectors anchors the truncation against the
// published HMAC-SHA1 test vectors (RFC 2202), taking the first 96 bits.
func TestChecksumHMACSHA196_RFC2202Vectors(t *testing.T) {
	cases := []struct {
		name string
		key  []byte
		data string
		want string // first 12 octets of the HMAC-SHA1 digest
	}{
		{
			name: "case1-0x0b-key-HiThere",
			key:  bytesRepeat(0x0b, 20),
			data: "Hi There",
			want: "b617318655057264e28bc0b6",
		},
		{
			name: "case2-Jefe",
			key:  []byte("Jefe"),
			data: "what do ya want for nothing?",
			want: "effcdf6ae5eb2fa2d27416d5",
		},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			got := pac.ChecksumHMACSHA196(tc.key, []byte(tc.data))
			if hex.EncodeToString(got) != tc.want {
				t.Fatalf("ChecksumHMACSHA196 = %s, want %s", hex.EncodeToString(got), tc.want)
			}
			if len(got) != 12 {
				t.Fatalf("tag length = %d, want 12", len(got))
			}
		})
	}
}

func bytesRepeat(b byte, n int) []byte {
	out := make([]byte, n)
	for i := range out {
		out[i] = b
	}
	return out
}

// TestDK_MatchesRawHMACSHA1 documents the DK primitive: DK(K,C) is HMAC-SHA1(K,C).
func TestDK_MatchesRawHMACSHA1(t *testing.T) {
	key := []byte("pac-dk-key")
	constant := pac.UsageConstant(pac.KeyUsageNonKerbCksumSalt) // 00 00 00 11
	if got, want := hex.EncodeToString(constant), "00000011"; got != want {
		t.Fatalf("UsageConstant(17) = %s, want %s", got, want)
	}

	mac := hmac.New(sha1.New, key)
	mac.Write(constant)
	want := mac.Sum(nil)
	got := pac.DK(key, constant)
	if !hmac.Equal(got, want) {
		t.Fatalf("DK mismatch: got %x want %x", got, want)
	}

	usageKey := pac.DeriveUsageKey(key, pac.KeyUsageNonKerbCksumSalt)
	if !hmac.Equal(usageKey, want) {
		t.Fatalf("DeriveUsageKey does not equal DK(key, uint32be(17))")
	}
}

// TestPBKDF2SHA1_RFC6070Vector validates the RFC 3962 password derivation
// building block against the published PBKDF2-HMAC-SHA1 vector.
func TestPBKDF2SHA1_RFC6070Vector(t *testing.T) {
	got := pac.PBKDF2SHA1([]byte("password"), []byte("salt"), 1, 20)
	want := "0c60c80f961f0e71f3a9b524af6012062fe037a6"
	if hex.EncodeToString(got) != want {
		t.Fatalf("PBKDF2SHA1 = %s, want %s", hex.EncodeToString(got), want)
	}

	aes128, err := pac.StringToKeyAES([]byte("password"), []byte("ATHENA.MIT.EDUalice"), 4096, 16)
	if err != nil {
		t.Fatalf("StringToKeyAES128: %v", err)
	}
	if len(aes128) != 16 {
		t.Fatalf("AES128 key length = %d", len(aes128))
	}
	if _, err := pac.StringToKeyAES(nil, nil, 1, 24); err == nil {
		t.Fatal("StringToKeyAES with 24-byte size should be rejected")
	}
}

// TestChecksumForType_KeyLengthEnforcement ensures the AES type and key size
// must agree (crypto/aes validates the key).
func TestChecksumForType_KeyLengthEnforcement(t *testing.T) {
	data := []byte("pac-bytes")
	if _, err := pac.ChecksumForType(pac.SigTypeHMACSHA196AES128, make([]byte, 32), data); err == nil {
		t.Fatal("AES128 type with 32-byte key must fail")
	}
	if _, err := pac.ChecksumForType(pac.SigTypeHMACSHA196AES256, make([]byte, 16), data); err == nil {
		t.Fatal("AES256 type with 16-byte key must fail")
	}
	if _, err := pac.ChecksumForType(0xDEADBEEF, make([]byte, 16), data); err == nil {
		t.Fatal("unknown signature type must fail")
	}
	tag, err := pac.ChecksumForType(pac.SigTypeHMACSHA196AES256, make([]byte, 32), data)
	if err != nil {
		t.Fatalf("AES256 checksum: %v", err)
	}
	if len(tag) != 12 {
		t.Fatalf("tag length = %d, want 12", len(tag))
	}
}

// TestChecksumHMACMD5_RFC2202Vector anchors the optional RC4-HMAC-MD5 PAC
// signature path (checksum type 0xFFFFFF76) against RFC 2202 case 1.
func TestChecksumHMACMD5_RFC2202Vector(t *testing.T) {
	key := bytesRepeat(0x0b, 16)
	got := pac.ChecksumHMACMD5(key, []byte("Hi There"))
	want := "9294727a3638bb1c13f48ef8158bfc9d"
	if hex.EncodeToString(got) != want {
		t.Fatalf("ChecksumHMACMD5 = %s, want %s", hex.EncodeToString(got), want)
	}
	tag, err := pac.ChecksumForType(pac.SigTypeHMACMD5RC4, key, []byte("pac"))
	if err != nil || len(tag) != 16 {
		t.Fatalf("RC4 ChecksumForType: tag=%x err=%v", tag, err)
	}
	if _, err := pac.ChecksumForType(pac.SigTypeHMACMD5RC4, make([]byte, 15), []byte("pac")); err == nil {
		t.Fatal("RC4 type with 15-byte key must fail")
	}
}
