package kerberos

import (
	"bytes"
	"encoding/hex"
	"strings"
	"testing"
)

func TestNfoldRFC3961Vectors(t *testing.T) {
	cases := []struct {
		input      string
		outputBits int
		wantHex    string
	}{
		{"012345", 64, "be072631276b1955"},
		{"password", 56, "78a07b6caf85fa"},
	}
	for _, tc := range cases {
		got, err := nfold([]byte(tc.input), tc.outputBits)
		if err != nil {
			t.Fatalf("nfold(%q, %d): %v", tc.input, tc.outputBits, err)
		}
		want, _ := hex.DecodeString(tc.wantHex)
		if !bytes.Equal(got, want) {
			t.Errorf("nfold(%q, %d) = %x, want %x", tc.input, tc.outputBits, got, want)
		}
	}
}

func TestRFC8009ChecksumKeyVector(t *testing.T) {
	base, _ := hex.DecodeString("3705d96080c17728a0e800eab6e0d23c")
	want, _ := hex.DecodeString("b31a018a48f54776f403e9a396325dc3")
	got, err := DeriveKerberosChecksumKey(ETypeAES128CTSHMACSHA256, base, 2)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(got, want) {
		t.Fatalf("AES128/SHA256 Kc = %x, want %x", got, want)
	}
}

func TestPACVerificationAcceptsLongTermAESKeys(t *testing.T) {
	now := fixedNow()
	logon, _ := buildLogonInfo(t, "alice", []uint32{513, 512}, false)
	serviceLongTerm := bytes.Repeat([]byte{0x51}, 32)
	kdcLongTerm := bytes.Repeat([]byte{0x52}, 32)
	serviceKc, err := DeriveKerberosChecksumKey(ETypeAES256CTSHMACSHA1, serviceLongTerm, KeyUsagePACChecksum)
	if err != nil {
		t.Fatal(err)
	}
	kdcKc, err := DeriveKerberosChecksumKey(ETypeAES256CTSHMACSHA1, kdcLongTerm, KeyUsagePACChecksum)
	if err != nil {
		t.Fatal(err)
	}
	pacRaw := buildPAC(t, pacBuildSpec{
		logon:      logon,
		clientName: "alice",
		authTime:   now,
		serviceKey: serviceKc,
		kdcKey:     kdcKc,
		serverAlg:  PACSignatureAlgorithmHMACSHA1_96AES256,
		serverType: PACChecksumHMACSHA1_96_AES256,
		kdcAlg:     PACSignatureAlgorithmHMACSHA1_96AES256,
		kdcType:    PACChecksumHMACSHA1_96_AES256,
	})
	principal := PrincipalName{NameType: NameTypePrincipal, NameString: []string{"alice"}}
	if _, err := VerifyPAC(pacRaw, now, principal, PACVerifyOptions{
		ServiceKey: serviceLongTerm,
		KDCKey:     kdcLongTerm,
	}); err != nil {
		t.Fatalf("long-term AES key verification: %v", err)
	}
}

func TestPACVerificationAcceptsAES128SHA256KDF(t *testing.T) {
	now := fixedNow()
	logon, _ := buildLogonInfo(t, "alice", []uint32{513}, false)
	serviceLongTerm := bytes.Repeat([]byte{0x61}, 32)
	kdcLongTerm := bytes.Repeat([]byte{0x62}, 16)
	serviceKc, err := DeriveKerberosChecksumKey(ETypeAES256CTSHMACSHA1, serviceLongTerm, KeyUsagePACChecksum)
	if err != nil {
		t.Fatal(err)
	}
	kdcKc, err := DeriveKerberosChecksumKey(ETypeAES128CTSHMACSHA256, kdcLongTerm, KeyUsagePACChecksum)
	if err != nil {
		t.Fatal(err)
	}
	pacRaw := buildPAC(t, pacBuildSpec{
		logon:      logon,
		clientName: "alice",
		authTime:   now,
		serviceKey: serviceKc,
		kdcKey:     kdcKc,
		serverAlg:  PACSignatureAlgorithmHMACSHA1_96AES256,
		serverType: PACChecksumHMACSHA1_96_AES256,
		kdcAlg:     PACSignatureAlgorithmHMACSHA256,
		kdcType:    PACChecksumHMACSHA256_128,
	})
	principal := PrincipalName{NameType: NameTypePrincipal, NameString: []string{"alice"}}
	if _, err := VerifyPAC(pacRaw, now, principal, PACVerifyOptions{
		ServiceKey: serviceLongTerm,
		KDCKey:     kdcLongTerm,
	}); err != nil {
		t.Fatalf("AES128/SHA256 KDF verification: %v", err)
	}
}

func TestChecksumKeyDerivationRejectsWrongLengths(t *testing.T) {
	if _, err := DeriveKerberosChecksumKey(ETypeAES256CTSHMACSHA1, make([]byte, 16), KeyUsagePACChecksum); err == nil {
		t.Fatal("accepted a short AES256 key")
	}
	if _, err := DeriveKerberosChecksumKey(ETypeAES128CTSHMACSHA1, make([]byte, 32), KeyUsagePACChecksum); err == nil {
		t.Fatal("accepted a long AES128 key")
	}
	if _, err := DeriveKerberosChecksumKey(ETypeRC4HMAC, make([]byte, 16), KeyUsagePACChecksum); err == nil ||
		!strings.Contains(err.Error(), "no PAC checksum KDF") {
		t.Fatalf("unsupported etype error = %v", err)
	}
}
