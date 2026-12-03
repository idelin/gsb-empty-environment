package dane_test

import (
	"errors"
	"testing"

	dane "formal.local/w04-f7a0b3d236"
)

func TestTLSAValidation(t *testing.T) {
	tests := []struct {
		name      string
		record    dane.TLSA
		wantValid bool
		wantErr   error
	}{
		{
			name:      "exact full certificate",
			record:    dane.TLSA{Usage: dane.UsageDANEEE, Selector: dane.SelectorCertificate, MatchingType: dane.MatchingExact, Association: []byte("der-cert")},
			wantValid: true,
		},
		{
			name:      "sha256 spki 32 bytes",
			record:    dane.TLSA{Usage: dane.UsagePKIXEE, Selector: dane.SelectorSPKI, MatchingType: dane.MatchingSHA256, Association: make([]byte, 32)},
			wantValid: true,
		},
		{
			name:      "sha512 certificate 64 bytes",
			record:    dane.TLSA{Usage: dane.UsageDANETA, Selector: dane.SelectorCertificate, MatchingType: dane.MatchingSHA512, Association: make([]byte, 64)},
			wantValid: true,
		},
		{
			name:      "reserved usage 4",
			record:    dane.TLSA{Usage: 4, Selector: 0, MatchingType: 0, Association: []byte("x")},
			wantValid: false,
			wantErr:   dane.ErrInvalidTLSA,
		},
		{
			name:      "private usage 255",
			record:    dane.TLSA{Usage: 255, Selector: 0, MatchingType: 0, Association: []byte("x")},
			wantValid: false,
			wantErr:   dane.ErrInvalidTLSA,
		},
		{
			name:      "reserved selector 2",
			record:    dane.TLSA{Usage: 3, Selector: 2, MatchingType: 0, Association: []byte("x")},
			wantValid: false,
			wantErr:   dane.ErrInvalidTLSA,
		},
		{
			name:      "reserved matching type 3",
			record:    dane.TLSA{Usage: 3, Selector: 0, MatchingType: 3, Association: []byte("x")},
			wantValid: false,
			wantErr:   dane.ErrInvalidTLSA,
		},
		{
			name:      "sha256 wrong length",
			record:    dane.TLSA{Usage: 3, Selector: 0, MatchingType: 1, Association: []byte("abc")},
			wantValid: false,
			wantErr:   dane.ErrInvalidTLSA,
		},
		{
			name:      "sha512 wrong length",
			record:    dane.TLSA{Usage: 3, Selector: 0, MatchingType: 2, Association: make([]byte, 63)},
			wantValid: false,
			wantErr:   dane.ErrInvalidTLSA,
		},
		{
			name:      "empty exact association",
			record:    dane.TLSA{Usage: 3, Selector: 0, MatchingType: 0, Association: nil},
			wantValid: false,
			wantErr:   dane.ErrInvalidTLSA,
		},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			if got := tt.record.Valid(); got != tt.wantValid {
				t.Fatalf("Valid() = %v, want %v", got, tt.wantValid)
			}
			err := tt.record.Validate()
			if tt.wantErr != nil && !errors.Is(err, tt.wantErr) {
				t.Fatalf("Validate() error = %v, want wrapping %v", err, tt.wantErr)
			}
			if tt.wantValid && err != nil {
				t.Fatalf("Validate() returned unexpected error: %v", err)
			}
			if !tt.wantValid && tt.wantErr == nil && err == nil {
				t.Fatalf("Validate() expected error for invalid record")
			}
		})
	}
}

func TestTLSAOwnerName(t *testing.T) {
	tests := []struct {
		name      string
		base      string
		port      uint16
		transport string
		want      string
	}{
		{name: "https tcp", base: "mail.example.com", port: 443, transport: "tcp", want: "_443._tcp.mail.example.com"},
		{name: "smtp submission with trailing dot", base: "mail.example.com.", port: 465, transport: "tcp", want: "_465._tcp.mail.example.com"},
		{name: "smtp 25", base: "mx.example.org", port: 25, transport: "tcp", want: "_25._tcp.mx.example.org"},
		{name: "dtls udp", base: "secure.example.net", port: 8443, transport: "udp", want: "_8443._udp.secure.example.net"},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			if got := dane.TLSAOwnerName(tt.base, tt.port, tt.transport); got != tt.want {
				t.Fatalf("TLSAOwnerName(%q, %d, %q) = %q, want %q", tt.base, tt.port, tt.transport, got, tt.want)
			}
		})
	}
}

func TestRecordSetUsableRecordsNilSafe(t *testing.T) {
	var recordSet *dane.RecordSet
	if got := recordSet.UsableRecords(); got != nil {
		t.Fatalf("nil RecordSet.UsableRecords() = %v, want nil", got)
	}
}
