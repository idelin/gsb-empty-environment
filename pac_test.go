package kerberos

import (
	"bytes"
	"encoding/binary"
	"errors"
	"strings"
	"testing"
	"time"
)

func testPACInputs(t *testing.T) ([]byte, *LogonInfo, PrincipalName, time.Time, []byte, []byte) {
	t.Helper()
	now := fixedNow()
	logon, _ := buildLogonInfo(t, "alice", []uint32{513, 512, 1100}, false)
	parsedLogon, err := ParseLogonInfo(logon)
	if err != nil {
		t.Fatalf("ParseLogonInfo: %v", err)
	}
	serviceKey := bytes.Repeat([]byte{0x11}, 32)
	kdcKey := bytes.Repeat([]byte{0x22}, 32)
	pacRaw := buildPAC(t, pacBuildSpec{
		logon:      logon,
		clientName: "alice",
		authTime:   now,
		serviceKey: serviceKey,
		kdcKey:     kdcKey,
	})
	return pacRaw, parsedLogon, PrincipalName{NameType: NameTypePrincipal, NameString: []string{"alice"}}, now, serviceKey, kdcKey
}

func TestParseAndVerifyPACDoubleSignature(t *testing.T) {
	pacRaw, logon, principal, authTime, serviceKey, kdcKey := testPACInputs(t)
	pac, err := VerifyPAC(pacRaw, authTime, principal, PACVerifyOptions{ServiceKey: serviceKey, KDCKey: kdcKey})
	if err != nil {
		t.Fatalf("VerifyPAC: %v", err)
	}
	if pac.Version != 0 || len(pac.Buffers) != 4 {
		t.Fatalf("unexpected PAC header: version=%d buffers=%d", pac.Version, len(pac.Buffers))
	}
	if len(pac.LogonInfo.GroupIDs) != 3 || pac.LogonInfo.GroupIDs[1] != 512 {
		t.Fatalf("unexpected groups: %#v", pac.LogonInfo.GroupIDs)
	}
	if pac.LogonInfo.DomainSID == nil || pac.LogonInfo.GroupSIDs[1].String() != "S-1-5-21-1111111111-222222222-333333333-512" {
		t.Fatalf("unexpected domain/group SID: %#v %#v", pac.LogonInfo.DomainSID, pac.LogonInfo.GroupSIDs)
	}
	if !pac.LogonInfo.IsMemberOfRID(512) {
		t.Fatal("Domain Admins RID not visible")
	}
	if logon.UserID != 1000 || !logon.IsMemberOfRID(1100) {
		t.Fatalf("unexpected logon info: %#v", logon)
	}

	canonical := pac.CanonicalBytes()
	serverSig := hmacSHA1Raw(serviceKey, canonical)
	kdcSig := hmacSHA256Raw(kdcKey, canonical)
	if !bytes.Equal(serverSig, pac.ServerChecksum.Signature) {
		t.Fatal("SERVER_CHECKSUM was not computed over the canonical zero-signature PAC")
	}
	if !bytes.Equal(kdcSig, pac.KDCPrivSvrChecksum.Signature) {
		t.Fatal("PRIVSVR_CHECKSUM was not computed over the canonical zero-signature PAC")
	}

	if bytes.Equal(pac.Raw, canonical) {
		t.Fatal("canonicalization did not clear checksum values")
	}
	for _, b := range pac.Buffers {
		switch b.Type {
		case PACInfoTypeServerChecksum, PACInfoTypePrivSvrChecksum:
			start := int(b.Offset) + 4
			end := int(b.Offset) + int(b.Size)
			for _, x := range canonical[start:end] {
				if x != 0 {
					t.Fatal("canonical PAC contains a nonzero checksum byte")
				}
			}
		}
	}
}

func TestPACWithNDRHeaderAndIntegration(t *testing.T) {
	now := fixedNow()
	logon, _ := buildLogonInfo(t, "alice", []uint32{513, 512}, true)
	serviceKey := bytes.Repeat([]byte{0x31}, 32)
	kdcKey := bytes.Repeat([]byte{0x32}, 32)
	pacRaw := buildPAC(t, pacBuildSpec{
		logon:      logon,
		clientName: "alice",
		authTime:   now,
		serviceKey: serviceKey,
		kdcKey:     kdcKey,
	})

	inner := authDataDER(AuthorizationDataEntry{ADType: ADWin2KPAC, ADData: pacRaw})
	ticketDER := buildEncTicketPart(t, encTicketSpec{
		flags:     validEncTicketSpec(now).flags,
		authTime:  now.Add(-2 * time.Minute),
		startTime: validEncTicketSpec(now).startTime,
		endTime:   now.Add(4 * time.Hour),
		renewTill: validEncTicketSpec(now).renewTill,
		authData:  []AuthorizationDataEntry{{ADType: ADIfRelevant, ADData: inner}},
	})
	ticket, err := ParseEncTicketPart(ticketDER)
	if err != nil {
		t.Fatal(err)
	}
	extracted, err := ticket.PAC()
	if err != nil {
		t.Fatalf("Extract PAC: %v", err)
	}
	if !bytes.Equal(extracted, pacRaw) {
		t.Fatal("extracted PAC differs")
	}
	verified, err := VerifyPAC(extracted, now, PrincipalName{NameType: NameTypePrincipal, NameString: []string{"alice"}},
		PACVerifyOptions{ServiceKey: serviceKey, KDCKey: kdcKey})
	if err != nil {
		t.Fatalf("verify NDR-header PAC: %v", err)
	}
	if verified.LogonInfo.EffectiveName != "alice" ||
		len(verified.LogonInfo.GroupIDs) != 2 ||
		verified.LogonInfo.GroupIDs[1] != 512 ||
		verified.LogonInfo.DomainSID == nil {
		t.Fatalf("real NDR LOGON_INFO was not decoded: %#v", verified.LogonInfo)
	}
}

func TestSilverTicketTamperedPrivilegedSIDRejected(t *testing.T) {
	pacRaw, _, principal, authTime, serviceKey, kdcKey := testPACInputs(t)
	logon, groupRIDOffset := buildLogonInfo(t, "alice", []uint32{513, 512}, false)
	_ = logon
	pacRaw = buildPAC(t, pacBuildSpec{
		logon:      logon,
		clientName: "alice",
		authTime:   authTime,
		serviceKey: serviceKey,
		kdcKey:     kdcKey,
	})
	parsed, err := ParsePAC(pacRaw)
	if err != nil {
		t.Fatal(err)
	}
	logonOffset := findPACBuffer(t, parsed, PACInfoTypeLogonInfo).Offset
	binary.LittleEndian.PutUint32(pacRaw[int(logonOffset)+groupRIDOffset:], 512)

	wrongKDCKey := bytes.Repeat([]byte{0x99}, 32)
	resignPAC(t, pacRaw, serviceKey, wrongKDCKey, PACSignatureAlgorithmHMACSHA1_96AES256, PACSignatureAlgorithmHMACSHA256)
	_, err = VerifyPAC(pacRaw, authTime, principal, PACVerifyOptions{ServiceKey: serviceKey, KDCKey: kdcKey})
	if !errors.Is(err, ErrPACSignature) {
		t.Fatalf("silver ticket error = %v, want ErrPACSignature", err)
	}
	if !strings.Contains(err.Error(), "PRIVSVR_CHECKSUM") {
		t.Fatalf("silver ticket failed for the wrong reason: %v", err)
	}
}

func TestPACRejectsClientIdentityMismatch(t *testing.T) {
	pacRaw, _, _, authTime, serviceKey, kdcKey := testPACInputs(t)
	_, err := VerifyPAC(pacRaw, authTime, PrincipalName{NameType: NameTypePrincipal, NameString: []string{"bob"}},
		PACVerifyOptions{ServiceKey: serviceKey, KDCKey: kdcKey})
	if !errors.Is(err, ErrPACClientInfo) {
		t.Fatalf("client principal mismatch error = %v", err)
	}

	_, err = VerifyPAC(pacRaw, authTime.Add(time.Second), PrincipalName{NameType: NameTypePrincipal, NameString: []string{"alice"}},
		PACVerifyOptions{ServiceKey: serviceKey, KDCKey: kdcKey})
	if !errors.Is(err, ErrPACClientInfo) {
		t.Fatalf("ClientId mismatch error = %v", err)
	}

	now := fixedNow()
	logon, _ := buildLogonInfo(t, "alice", []uint32{513}, false)
	realmPAC := buildPAC(t, pacBuildSpec{
		logon:      logon,
		clientName: "alice@EXAMPLE.COM",
		authTime:   now,
		serviceKey: serviceKey,
		kdcKey:     kdcKey,
	})
	_, err = VerifyPAC(realmPAC, now, PrincipalName{NameType: NameTypePrincipal, NameString: []string{"alice"}},
		PACVerifyOptions{ServiceKey: serviceKey, KDCKey: kdcKey, ExpectedClientRealm: "EXAMPLE.COM"})
	if err != nil {
		t.Fatalf("realm-qualified CLIENT_INFO rejected: %v", err)
	}
}

func TestPACRejectsBufferOverlapAndBoundsViolations(t *testing.T) {
	base, _, principal, authTime, serviceKey, kdcKey := testPACInputs(t)
	logon := findPACBuffer(t, mustParsePAC(t, base), PACInfoTypeLogonInfo)
	server := findPACBuffer(t, mustParsePAC(t, base), PACInfoTypeServerChecksum)

	t.Run("overlap", func(t *testing.T) {
		raw := bytes.Clone(base)
		putPACBufferOffset(raw, server.Type, logon.Offset)
		_, err := ParsePAC(raw)
		if !errors.Is(err, ErrPACBuffer) {
			t.Fatalf("overlap error = %v", err)
		}
	})
	t.Run("out of bounds", func(t *testing.T) {
		raw := bytes.Clone(base)
		putPACBufferOffset(raw, server.Type, uint64(len(raw)+8))
		_, err := ParsePAC(raw)
		if !errors.Is(err, ErrPACBuffer) {
			t.Fatalf("out-of-bounds error = %v", err)
		}
	})
	t.Run("unaligned", func(t *testing.T) {
		raw := bytes.Clone(base)
		putPACBufferOffset(raw, server.Type, logon.Offset+1)
		_, err := ParsePAC(raw)
		if !errors.Is(err, ErrPACBuffer) {
			t.Fatalf("unaligned error = %v", err)
		}
	})
	t.Run("zero size", func(t *testing.T) {
		raw := bytes.Clone(base)
		putPACBufferSize(raw, server.Type, 0)
		_, err := ParsePAC(raw)
		if !errors.Is(err, ErrPACBuffer) {
			t.Fatalf("zero-size error = %v", err)
		}
	})
	t.Run("duplicate type", func(t *testing.T) {
		raw := bytes.Clone(base)
		putPACBufferType(raw, PACInfoTypePrivSvrChecksum, PACInfoTypeServerChecksum)
		_, err := ParsePAC(raw)
		if !errors.Is(err, ErrPACBuffer) {
			t.Fatalf("duplicate error = %v", err)
		}
	})
	t.Run("missing KDC checksum", func(t *testing.T) {
		raw := bytes.Clone(base)
		putPACBufferType(raw, PACInfoTypePrivSvrChecksum, 99)
		_, err := ParsePAC(raw)
		if !errors.Is(err, ErrPAC) {
			t.Fatalf("missing error = %v", err)
		}
	})

	// Ensure the untouched sample still verifies after the table-driven damage
	// tests operate only on copies.
	if _, err := VerifyPAC(base, authTime, principal, PACVerifyOptions{ServiceKey: serviceKey, KDCKey: kdcKey}); err != nil {
		t.Fatalf("base PAC was mutated: %v", err)
	}
}

func TestPACRejectsWrongKeysAndUnknownChecksum(t *testing.T) {
	pacRaw, _, principal, authTime, serviceKey, kdcKey := testPACInputs(t)
	if _, err := VerifyPAC(pacRaw, authTime, principal, PACVerifyOptions{
		ServiceKey: bytes.Repeat([]byte{0x44}, 32),
		KDCKey:     kdcKey,
	}); !errors.Is(err, ErrPACSignature) {
		t.Fatalf("wrong service key error = %v", err)
	}
	if _, err := VerifyPAC(pacRaw, authTime, principal, PACVerifyOptions{
		ServiceKey: serviceKey,
		KDCKey:     bytes.Repeat([]byte{0x44}, 32),
	}); !errors.Is(err, ErrPACSignature) {
		t.Fatalf("wrong KDC key error = %v", err)
	}

	raw := bytes.Clone(pacRaw)
	p := mustParsePAC(t, raw)
	server := findPACBuffer(t, p, PACInfoTypeServerChecksum)
	binary.LittleEndian.PutUint32(raw[server.Offset:], 0xdeadbeef)
	if _, err := VerifyPAC(raw, authTime, principal, PACVerifyOptions{ServiceKey: serviceKey, KDCKey: kdcKey}); !errors.Is(err, ErrPACSignature) {
		t.Fatalf("unknown checksum type error = %v", err)
	}
}

func TestPACAcceptsMSKDCcounterSignature(t *testing.T) {
	now := fixedNow()
	logon, _ := buildLogonInfo(t, "alice", []uint32{513}, false)
	serviceKey := bytes.Repeat([]byte{0x71}, 32)
	kdcKey := bytes.Repeat([]byte{0x72}, 32)
	pacRaw := buildPAC(t, pacBuildSpec{
		logon:      logon,
		clientName: "alice",
		authTime:   now,
		serviceKey: serviceKey,
		kdcKey:     kdcKey,
		serverAlg:  PACSignatureAlgorithmHMACSHA1_96AES256,
		serverType: PACChecksumHMACSHA1_96_AES256,
		kdcAlg:     PACSignatureAlgorithmHMACSHA1_96AES256,
		kdcType:    PACChecksumHMACSHA1_96_AES256,
	})
	p := mustParsePAC(t, pacRaw)
	kdc := findPACBuffer(t, p, PACInfoTypePrivSvrChecksum)
	counter := hmacSHA1Raw(kdcKey, p.ServerChecksum.Signature)
	copy(pacRaw[kdc.Offset+4:], counter)
	if _, err := VerifyPAC(pacRaw, now, PrincipalName{NameType: NameTypePrincipal, NameString: []string{"alice"}},
		PACVerifyOptions{ServiceKey: serviceKey, KDCKey: kdcKey}); err != nil {
		t.Fatalf("MS-PAC KDC counter-signature rejected: %v", err)
	}
}

func TestPACRejectsDeepOrDuplicateAuthorizationData(t *testing.T) {
	pacRaw, _, _, _, _, _ := testPACInputs(t)
	inner := authDataDER(AuthorizationDataEntry{ADType: ADWin2KPAC, ADData: pacRaw})
	dup := []AuthorizationDataEntry{
		{ADType: ADIfRelevant, ADData: inner},
		{ADType: ADIfRelevant, ADData: inner},
	}
	if _, err := ExtractPAC(dup); !errors.Is(err, ErrPAC) {
		t.Fatalf("duplicate PAC error = %v", err)
	}

	var nested []byte
	for i := 0; i < 10; i++ {
		nested = authDataDER(AuthorizationDataEntry{ADType: ADIfRelevant, ADData: nested})
	}
	if nested == nil {
		t.Fatal("failed to build nested authorization data")
	}
	if _, err := ExtractPAC([]AuthorizationDataEntry{{ADType: ADIfRelevant, ADData: nested}}); err == nil {
		t.Fatal("accepted excessively deep AD-IF-RELEVANT nesting")
	}
}

func mustParsePAC(t *testing.T, raw []byte) *PAC {
	t.Helper()
	p, err := ParsePAC(raw)
	if err != nil {
		t.Fatalf("ParsePAC: %v", err)
	}
	return p
}

func findPACBuffer(t *testing.T, p *PAC, typ uint32) PACInfoBuffer {
	t.Helper()
	for _, b := range p.Buffers {
		if b.Type == typ {
			return b
		}
	}
	t.Fatalf("PAC buffer type %d not found", typ)
	return PACInfoBuffer{}
}

func pacDirectoryIndex(raw []byte, typ uint32) int {
	count := int(binary.LittleEndian.Uint32(raw[0:4]))
	for i := 0; i < count; i++ {
		base := 8 + i*16
		if binary.LittleEndian.Uint32(raw[base:]) == typ {
			return base
		}
	}
	return -1
}

func putPACBufferOffset(raw []byte, typ uint32, offset uint64) {
	base := pacDirectoryIndex(raw, typ)
	binary.LittleEndian.PutUint64(raw[base+8:], offset)
}

func putPACBufferSize(raw []byte, typ uint32, size uint32) {
	base := pacDirectoryIndex(raw, typ)
	binary.LittleEndian.PutUint32(raw[base+4:], size)
}

func putPACBufferType(raw []byte, oldType, newType uint32) {
	base := pacDirectoryIndex(raw, oldType)
	binary.LittleEndian.PutUint32(raw[base:], newType)
}
