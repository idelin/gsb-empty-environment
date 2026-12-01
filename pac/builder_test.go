package pac_test

import (
	"bytes"
	"encoding/binary"
	"testing"
	"time"
	"unicode/utf16"

	"formal.local/w02-ac3c5e0d6f/pac"
)

// Synthetic test domains, timestamps and keys (no real secrets).
var (
	testDomainSID = &pac.SID{
		Revision:     1,
		Authority:    [6]byte{0, 0, 0, 0, 0, 5}, // NT Authority
		SubAuthority: []uint32{21, 1000, 2000, 3000},
	}
	testForestRootSID = &pac.SID{
		Revision:     1,
		Authority:    [6]byte{0, 0, 0, 0, 0, 5},
		SubAuthority: []uint32{21, 111, 222, 333},
	}
	evilForestSID = &pac.SID{
		Revision:     1,
		Authority:    [6]byte{0, 0, 0, 0, 0, 5},
		SubAuthority: []uint32{21, 9001, 9002, 9003},
	}
	testAuthTime = time.Date(2026, 1, 2, 3, 4, 5, 0, time.UTC)

	serviceKey128  = bytes.Repeat([]byte{0x11}, 16)
	kdcKey128      = bytes.Repeat([]byte{0x22}, 16)
	serviceKey256  = bytes.Repeat([]byte{0x33}, 32)
	kdcKey256      = bytes.Repeat([]byte{0x44}, 32)
	attackerKDCKey = bytes.Repeat([]byte{0x55}, 32)
)

func sidWithRID(domain *pac.SID, rid uint32) *pac.SID {
	return pac.SIDFromDomainRID(domain, rid)
}

func mustSIDBytes(t *testing.T, sid *pac.SID) []byte {
	t.Helper()
	b, err := sid.MarshalBinary()
	if err != nil {
		t.Fatalf("marshal SID %s: %v", sid, err)
	}
	return b
}

func utf16LE(s string) []byte {
	units := utf16.Encode([]rune(s))
	out := make([]byte, 2*len(units))
	for i, unit := range units {
		binary.LittleEndian.PutUint16(out[2*i:], unit)
	}
	return out
}

func putU16(buf *bytes.Buffer, v uint16) {
	var b [2]byte
	binary.LittleEndian.PutUint16(b[:], v)
	buf.Write(b[:])
}

func putU32(buf *bytes.Buffer, v uint32) {
	var b [4]byte
	binary.LittleEndian.PutUint32(b[:], v)
	buf.Write(b[:])
}

func putU64(buf *bytes.Buffer, v uint64) {
	var b [8]byte
	binary.LittleEndian.PutUint64(b[:], v)
	buf.Write(b[:])
}

type sidAttribute struct {
	sid        *pac.SID
	attributes uint32
}

type logonSpec struct {
	logonTime       time.Time
	effectiveName   string
	fullName        string
	logonServer     string
	logonDomainName string
	logonCount      uint16
	badPwdCount     uint16
	userID          uint32
	primaryGroupID  uint32
	groupRIDs       []uint32
	userFlags       uint32
	logonDomain     *pac.SID
	resourceDomain  *pac.SID
	resourceRIDs    []uint32
	extraSids       []sidAttribute
}

func defaultLogonSpec() logonSpec {
	return logonSpec{
		logonTime:       testAuthTime,
		effectiveName:   "alice",
		fullName:        "Alice Example",
		logonServer:     "DC01",
		logonDomainName: "CORP",
		logonCount:      3,
		userID:          1104,
		primaryGroupID:  513,
		groupRIDs:       []uint32{513, 512},
		userFlags:       pac.UserFlagLogonExtraSids | pac.UserFlagLogonResourceGrp,
		logonDomain:     testDomainSID,
		resourceDomain:  testDomainSID,
		resourceRIDs:    []uint32{513},
		extraSids: []sidAttribute{
			{sid: sidWithRID(testForestRootSID, 1100), attributes: 0x7},
		},
	}
}

// buildLogonBlob serializes a KERB_VALIDATION_INFO in the PAC flat NDR style:
// a fixed stream with inline domain SIDs and 4-byte offsets to out-of-line
// UTF-16 strings, GROUP_MEMBERSHIP arrays and KERB_SID_AND_ATTRIBUTES arrays.
func buildLogonBlob(t *testing.T, spec logonSpec) []byte {
	t.Helper()
	var fixed bytes.Buffer

	// writeUnicodeHeader emits Length/MaxLength and a zero Buffer offset,
	// returning the patch position of the offset field.
	writeUnicodeHeader := func(name string) int {
		nameBytes := utf16LE(name)
		putU16(&fixed, uint16(len(nameBytes)))
		putU16(&fixed, uint16(len(nameBytes)+2))
		pos := fixed.Len()
		putU32(&fixed, 0)
		return pos
	}
	writePlaceholderU32 := func() int {
		pos := fixed.Len()
		putU32(&fixed, 0)
		return pos
	}

	// Six FILETIME fields.
	ft := pac.TimeToFiletime(spec.logonTime)
	putU64(&fixed, ft) // LogonTime
	putU64(&fixed, 0)  // LogoffTime
	putU64(&fixed, 0)  // KickOffTime
	putU64(&fixed, ft) // PasswordLastSet
	putU64(&fixed, 0)  // PasswordCanChange
	putU64(&fixed, 0)  // PasswordMustChange

	effPatch := writeUnicodeHeader(spec.effectiveName)
	fullPatch := writeUnicodeHeader(spec.fullName)
	scriptPatch := writeUnicodeHeader("")
	profilePatch := writeUnicodeHeader("")
	homePatch := writeUnicodeHeader("")
	homeDrivePatch := writeUnicodeHeader("")

	putU16(&fixed, spec.logonCount)
	putU16(&fixed, spec.badPwdCount)
	putU32(&fixed, spec.userID)
	putU32(&fixed, spec.primaryGroupID)
	putU32(&fixed, uint32(len(spec.groupRIDs)))
	groupArrayPatch := writePlaceholderU32()
	putU32(&fixed, spec.userFlags)
	fixed.Write(make([]byte, 16)) // UserSessionKey (MUST be zero in PAC)

	userLogonPatch := writeUnicodeHeader("")
	serverPatch := writeUnicodeHeader(spec.logonServer)
	domainNamePatch := writeUnicodeHeader(spec.logonDomainName)

	domainSID := spec.logonDomain
	if domainSID == nil {
		domainSID = testDomainSID
	}
	fixed.Write(mustSIDBytes(t, domainSID)) // LogonDomainId (inline)
	putU32(&fixed, 0)                       // Reserved1[0]
	putU32(&fixed, 0)                       // Reserved1[1]
	putU32(&fixed, 0x00000200)              // UserAccountControl: UF_NORMAL_ACCOUNT
	putU32(&fixed, 0)                       // SubAuthStatus
	putU64(&fixed, 0)                       // LastSuccessfulILogon
	putU64(&fixed, 0x7FFFFFFFFFFFFFFF)      // LastFailedILogon (never logged on)
	putU32(&fixed, 0)                       // FailedILogonCount
	putU32(&fixed, 0)                       // Reserved3
	putU32(&fixed, uint32(len(spec.extraSids)))
	extraArrayPatch := writePlaceholderU32()

	resourceDomain := spec.resourceDomain
	if resourceDomain == nil {
		resourceDomain = domainSID
	}
	fixed.Write(mustSIDBytes(t, resourceDomain)) // ResourceGroupDomainSid (inline)
	putU32(&fixed, uint32(len(spec.resourceRIDs)))
	resourceArrayPatch := writePlaceholderU32()

	fixedBytes := fixed.Bytes()
	fixedLen := len(fixedBytes)
	var area bytes.Buffer
	alloc := func(data []byte, alignment int) uint32 {
		for (fixedLen+area.Len())%alignment != 0 {
			area.WriteByte(0)
		}
		offset := uint32(fixedLen + area.Len())
		area.Write(data)
		return offset
	}
	patchU32 := func(pos int, value uint32) {
		binary.LittleEndian.PutUint32(fixedBytes[pos:pos+4], value)
	}
	allocString := func(patchPos int, value string) {
		if value == "" {
			return // placeholder offset 0 is valid for Length 0
		}
		patchU32(patchPos, alloc(utf16LE(value), 2))
	}

	allocString(effPatch, spec.effectiveName)
	allocString(fullPatch, spec.fullName)
	_ = scriptPatch
	_ = profilePatch
	_ = homePatch
	_ = homeDrivePatch
	allocString(userLogonPatch, "")
	allocString(serverPatch, spec.logonServer)
	allocString(domainNamePatch, spec.logonDomainName)

	if len(spec.groupRIDs) > 0 {
		groupArray := make([]byte, 0, len(spec.groupRIDs)*8)
		for _, rid := range spec.groupRIDs {
			var entry [8]byte
			binary.LittleEndian.PutUint32(entry[0:4], rid)
			binary.LittleEndian.PutUint32(entry[4:8], 0x7)
			groupArray = append(groupArray, entry[:]...)
		}
		patchU32(groupArrayPatch, alloc(groupArray, 4))
	}

	if len(spec.extraSids) > 0 {
		entries := make([]byte, 0, len(spec.extraSids)*8)
		for _, extra := range spec.extraSids {
			sidOffset := alloc(mustSIDBytes(t, extra.sid), 4)
			var entry [8]byte
			binary.LittleEndian.PutUint32(entry[0:4], sidOffset)
			binary.LittleEndian.PutUint32(entry[4:8], extra.attributes)
			entries = append(entries, entry[:]...)
		}
		patchU32(extraArrayPatch, alloc(entries, 4))
	}

	if len(spec.resourceRIDs) > 0 {
		resourceArray := make([]byte, 0, len(spec.resourceRIDs)*8)
		for _, rid := range spec.resourceRIDs {
			var entry [8]byte
			binary.LittleEndian.PutUint32(entry[0:4], rid)
			binary.LittleEndian.PutUint32(entry[4:8], 0x7)
			resourceArray = append(resourceArray, entry[:]...)
		}
		patchU32(resourceArrayPatch, alloc(resourceArray, 4))
	}

	return append(append([]byte{}, fixedBytes...), area.Bytes()...)
}

type pacConfig struct {
	sigType       uint32
	privSigType   uint32
	serviceKey    []byte
	kdcKey        []byte
	clientName    string
	clientTime    time.Time
	logon         logonSpec
	requestorSID  *pac.SID // nil => logon domain + UserID
	includeAttrs  bool
	includeReqSID bool
	// forgeKDCKey signs the type-7 tag with an attacker/wrong key (Silver).
	forgeKDCKey []byte
	// corruptKDCTag overwrites the type-7 tag after a correct signature.
	corruptKDCTag bool
	// mutate runs after signing and may tamper with the raw PAC.
	mutate func(raw []byte)
}

func defaultPacConfig() pacConfig {
	logon := defaultLogonSpec()
	return pacConfig{
		sigType:       pac.SigTypeHMACSHA196AES128,
		privSigType:   pac.SigTypeHMACSHA196AES128,
		serviceKey:    serviceKey128,
		kdcKey:        kdcKey128,
		clientName:    "alice",
		clientTime:    testAuthTime,
		logon:         logon,
		includeAttrs:  true,
		includeReqSID: true,
	}
}

func signaturePlaceholder(sigType uint32) []byte {
	tagLength := 12
	if sigType == pac.SigTypeHMACMD5RC4 {
		tagLength = 16
	}
	buf := &bytes.Buffer{}
	putU32(buf, sigType)
	buf.Write(make([]byte, tagLength))
	return buf.Bytes()
}

// buildPAC assembles a complete, correctly double-signed PAC from cfg.
func buildPAC(t *testing.T, cfg pacConfig) []byte {
	t.Helper()
	privType := cfg.privSigType
	if privType == 0 {
		privType = cfg.sigType
	}

	logonBlob := buildLogonBlob(t, cfg.logon)
	clientBlob := func() []byte {
		buf := &bytes.Buffer{}
		putU64(buf, pac.TimeToFiletime(cfg.clientTime))
		nameBytes := utf16LE(cfg.clientName)
		putU16(buf, uint16(len(nameBytes)))
		buf.Write(nameBytes)
		return buf.Bytes()
	}()
	attrsBlob := func() []byte {
		buf := &bytes.Buffer{}
		putU32(buf, 32) // FlagsLength in bits
		putU32(buf, 0)  // one Flags word
		return buf.Bytes()
	}()
	requestor := cfg.requestorSID
	if requestor == nil {
		domain := cfg.logon.logonDomain
		if domain == nil {
			domain = testDomainSID
		}
		requestor = sidWithRID(domain, cfg.logon.userID)
	}
	requestorBlob := mustSIDBytes(t, requestor)
	serverPlaceholder := signaturePlaceholder(cfg.sigType)
	privPlaceholder := signaturePlaceholder(privType)

	type entry struct {
		bufferType uint32
		payload    []byte
	}
	entries := []entry{
		{pac.TypeLogonInfo, logonBlob},
		{pac.TypeServerChecksum, serverPlaceholder},
		{pac.TypePrivSvrChecksum, privPlaceholder},
		{pac.TypeClientInfo, clientBlob},
	}
	if cfg.includeAttrs {
		entries = append(entries, entry{pac.TypeAttributesInfo, attrsBlob})
	}
	if cfg.includeReqSID {
		entries = append(entries, entry{pac.TypeRequestorSID, requestorBlob})
	}

	var out bytes.Buffer
	directoryEnd := 8 + 16*len(entries)
	header := make([]byte, directoryEnd)
	binary.LittleEndian.PutUint32(header[0:4], uint32(len(entries)))
	binary.LittleEndian.PutUint32(header[4:8], 0) // Version == 0
	for i, e := range entries {
		entryOff := 8 + 16*i
		binary.LittleEndian.PutUint32(header[entryOff:entryOff+4], e.bufferType)
		binary.LittleEndian.PutUint32(header[entryOff+4:entryOff+8], uint32(len(e.payload)))
	}
	out.Write(header)

	type placement struct {
		dirOffsetPos int
		tagAbs       int
	}
	placements := make(map[uint32]placement)
	for i, e := range entries {
		for out.Len()%8 != 0 {
			out.WriteByte(0)
		}
		bufferStart := out.Len()
		dirOffsetPos := 8 + 16*i + 8
		binary.LittleEndian.PutUint64(header[dirOffsetPos:dirOffsetPos+8], uint64(bufferStart))
		out.Write(e.payload)
		tagAbs := -1
		if e.bufferType == pac.TypeServerChecksum || e.bufferType == pac.TypePrivSvrChecksum {
			tagAbs = bufferStart + 4
		}
		placements[e.bufferType] = placement{dirOffsetPos: dirOffsetPos, tagAbs: tagAbs}
	}

	raw := append([]byte(nil), out.Bytes()...)
	// Directory offset patches were written into header, but out already got
	// header bytes before patching; patch the same positions in raw now.
	for _, e := range entries {
		p := placements[e.bufferType]
		// The offset value was patched into `header`; copy the 8 bytes.
		copy(raw[p.dirOffsetPos:p.dirOffsetPos+8], header[p.dirOffsetPos:p.dirOffsetPos+8])
	}

	serverTagPos := placements[pac.TypeServerChecksum].tagAbs
	privTagPos := placements[pac.TypePrivSvrChecksum].tagAbs

	serverSig, err := pac.ChecksumForType(cfg.sigType, cfg.serviceKey, raw)
	if err != nil {
		t.Fatalf("compute server signature: %v", err)
	}
	copy(raw[serverTagPos:serverTagPos+len(serverSig)], serverSig)

	kdcKey := cfg.kdcKey
	if cfg.forgeKDCKey != nil {
		kdcKey = cfg.forgeKDCKey
	}
	kdcSig, err := pac.ChecksumForType(privType, kdcKey, serverSig)
	if err != nil {
		t.Fatalf("compute KDC signature: %v", err)
	}
	copy(raw[privTagPos:privTagPos+len(kdcSig)], kdcSig)

	if cfg.corruptKDCTag {
		for i := 0; i < 12; i++ {
			raw[privTagPos+i] = 0x42
		}
	}
	if cfg.mutate != nil {
		cfg.mutate(raw)
	}
	return raw
}
