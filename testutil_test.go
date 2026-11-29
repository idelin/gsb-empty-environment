package kerberos

import (
	"bytes"
	"crypto/hmac"
	"crypto/sha1"
	"crypto/sha256"
	"encoding/binary"
	"testing"
	"time"
	"unicode/utf16"
)

func tlv(tag byte, content []byte) []byte {
	out := []byte{tag}
	n := len(content)
	switch {
	case n < 128:
		out = append(out, byte(n))
	default:
		var lenBytes []byte
		for x := n; x > 0; x >>= 8 {
			lenBytes = append([]byte{byte(x)}, lenBytes...)
		}
		out = append(out, 0x80|byte(len(lenBytes)))
		out = append(out, lenBytes...)
	}
	return append(out, content...)
}

func seq(parts ...[]byte) []byte {
	var body []byte
	for _, part := range parts {
		body = append(body, part...)
	}
	return tlv(tagSequence, body)
}

func ctx(n int, content []byte) []byte {
	return tlv(byte(tagContextConstructed+byte(n)), content)
}

func app(n int, content []byte) []byte {
	return tlv(byte(0x60+byte(n)), content)
}

func integer(v uint64) []byte {
	if v == 0 {
		return tlv(tagInteger, []byte{0})
	}
	var body []byte
	for x := v; x > 0; x >>= 8 {
		body = append([]byte{byte(x)}, body...)
	}
	if body[0]&0x80 != 0 {
		body = append([]byte{0}, body...)
	}
	return tlv(tagInteger, body)
}

func generalString(s string) []byte {
	return tlv(tagGeneralString, []byte(s))
}

func octets(b []byte) []byte {
	return tlv(tagOctetString, b)
}

func bitString32(v uint32) []byte {
	return tlv(tagBitString, []byte{0, byte(v >> 24), byte(v >> 16), byte(v >> 8), byte(v)})
}

func principalDER(p PrincipalName) []byte {
	parts := make([][]byte, 0, len(p.NameString))
	for _, component := range p.NameString {
		parts = append(parts, generalString(component))
	}
	return seq(
		ctx(0, integer(uint64(uint32(p.NameType)))),
		ctx(1, seq(parts...)),
	)
}

func encryptedDataDER(etype int32, cipher []byte, withKVNO bool) []byte {
	parts := [][]byte{
		ctx(0, integer(uint64(uint32(etype)))),
	}
	if withKVNO {
		parts = append(parts, ctx(1, integer(3)))
	}
	parts = append(parts, ctx(2, octets(cipher)))
	return seq(parts...)
}

func ticketDER(realm string, sname PrincipalName, etype int32) []byte {
	return app(ApplicationTicket, seq(
		ctx(0, integer(5)),
		ctx(1, generalString(realm)),
		ctx(2, principalDER(sname)),
		ctx(3, encryptedDataDER(etype, []byte("opaque-ticket-ciphertext"), true)),
	))
}

func authDataDER(entries ...AuthorizationDataEntry) []byte {
	parts := make([][]byte, 0, len(entries))
	for _, entry := range entries {
		parts = append(parts, seq(
			ctx(0, integer(uint64(uint32(entry.ADType)))),
			ctx(1, octets(entry.ADData)),
		))
	}
	return seq(parts...)
}

type encTicketSpec struct {
	flags     TicketFlags
	authTime  time.Time
	startTime *time.Time
	endTime   time.Time
	renewTill *time.Time
	authData  []AuthorizationDataEntry
}

func buildEncTicketPart(t *testing.T, spec encTicketSpec) []byte {
	t.Helper()
	parts := [][]byte{
		ctx(0, bitString32(uint32(spec.flags))),
		ctx(1, seq(
			ctx(0, integer(uint64(ETypeAES256CTSHMACSHA1))),
			ctx(1, octets(bytes.Repeat([]byte{0x42}, 32))),
		)),
		ctx(2, generalString("EXAMPLE.COM")),
		ctx(3, principalDER(PrincipalName{NameType: NameTypePrincipal, NameString: []string{"alice"}})),
		ctx(4, seq(
			ctx(0, integer(0)),
			ctx(1, octets(nil)),
		)),
		ctx(5, generalString(FormatKerberosTime(spec.authTime))),
	}
	if spec.startTime != nil {
		parts = append(parts, ctx(6, generalString(FormatKerberosTime(*spec.startTime))))
	}
	parts = append(parts, ctx(7, generalString(FormatKerberosTime(spec.endTime))))
	if spec.renewTill != nil {
		parts = append(parts, ctx(8, generalString(FormatKerberosTime(*spec.renewTill))))
	}
	if spec.authData != nil {
		parts = append(parts, ctx(10, authDataDER(spec.authData...)))
	}
	return app(ApplicationEncTicketPart, seq(parts...))
}

type kdcReplySpec struct {
	application int
	messageType int32
	pvnoTLV     []byte
	etype       int32
	fields      [][]byte
	tail        []byte
}

func buildKDCReply(t *testing.T, spec kdcReplySpec) []byte {
	t.Helper()
	if spec.application == 0 {
		spec.application = ApplicationASReply
	}
	if spec.messageType == 0 {
		spec.messageType = MessageTypeASReply
	}
	if spec.pvnoTLV == nil {
		spec.pvnoTLV = integer(5)
	}
	if spec.etype == 0 {
		spec.etype = ETypeAES256CTSHMACSHA1
	}
	if spec.fields == nil {
		spec.fields = [][]byte{
			ctx(0, spec.pvnoTLV),
			ctx(1, integer(uint64(spec.messageType))),
			ctx(3, generalString("EXAMPLE.COM")),
			ctx(4, principalDER(PrincipalName{NameType: NameTypePrincipal, NameString: []string{"alice"}})),
			ctx(5, ticketDER("EXAMPLE.COM", PrincipalName{NameType: NameTypeSRV, NameString: []string{"HTTP", "server.example.com"}}, spec.etype)),
			ctx(6, encryptedDataDER(spec.etype, []byte("reply-ciphertext"), true)),
		}
	}
	body := seq(spec.fields...)
	body = append(body, spec.tail...)
	return app(spec.application, body)
}

func buildAPReq(t *testing.T, etype int32) []byte {
	t.Helper()
	return app(ApplicationAPReq, seq(
		ctx(0, integer(5)),
		ctx(1, integer(MessageTypeAPReq)),
		ctx(2, bitString32(0)),
		ctx(3, ticketDER("EXAMPLE.COM", PrincipalName{NameType: NameTypeSRV, NameString: []string{"HTTP", "server.example.com"}}, etype)),
		ctx(4, encryptedDataDER(etype, []byte("authenticator-ciphertext"), false)),
	))
}

type encKDCRepPartSpec struct {
	application int
	nonce       uint32
	flags       TicketFlags
	authTime    time.Time
	startTime   *time.Time
	endTime     time.Time
	renewTill   *time.Time
}

func buildEncKDCRepPart(t *testing.T, spec encKDCRepPartSpec) []byte {
	t.Helper()
	if spec.application == 0 {
		spec.application = ApplicationEncASRepPart
	}
	parts := [][]byte{
		ctx(0, bitString32(uint32(spec.flags))),
		ctx(1, seq(
			ctx(0, integer(uint64(ETypeAES256CTSHMACSHA1))),
			ctx(1, octets(bytes.Repeat([]byte{0x24}, 32))),
		)),
		ctx(2, seq(
			seq(ctx(0, integer(1)), ctx(1, generalString(FormatKerberosTime(spec.authTime)))),
		)),
		ctx(3, integer(uint64(spec.nonce))),
		ctx(5, generalString(FormatKerberosTime(spec.authTime))),
	}
	if spec.startTime != nil {
		parts = append(parts, ctx(6, generalString(FormatKerberosTime(*spec.startTime))))
	}
	parts = append(parts,
		ctx(7, generalString(FormatKerberosTime(spec.endTime))),
	)
	if spec.renewTill != nil {
		parts = append(parts, ctx(8, generalString(FormatKerberosTime(*spec.renewTill))))
	}
	parts = append(parts,
		ctx(9, generalString("EXAMPLE.COM")),
		ctx(10, principalDER(PrincipalName{NameType: NameTypeSRV, NameString: []string{"HTTP", "server.example.com"}})),
	)
	return app(spec.application, seq(parts...))
}

func utf16LE(s string) []byte {
	units := utf16.Encode([]rune(s))
	out := make([]byte, len(units)*2)
	for i, unit := range units {
		binary.LittleEndian.PutUint16(out[i*2:], unit)
	}
	return out
}

func domainSIDDER() []byte {
	subAuthorities := []uint32{21, 1111111111, 222222222, 333333333}
	out := []byte{1, byte(len(subAuthorities))}
	authority := []byte{0, 0, 0, 0, 0, 5}
	out = append(out, authority...)
	for _, sub := range subAuthorities {
		out = binary.LittleEndian.AppendUint32(out, sub)
	}
	return out
}

func putUnicodeField(payload []byte, fieldOffset int, value string, pointer int) {
	raw := utf16LE(value)
	binary.LittleEndian.PutUint16(payload[fieldOffset:], uint16(len(raw)))
	binary.LittleEndian.PutUint16(payload[fieldOffset+2:], uint16(len(raw)))
	binary.LittleEndian.PutUint32(payload[fieldOffset+4:], uint32(pointer))
}

func appendNDRUnicodeString(payload []byte, value string) ([]byte, int) {
	raw := utf16LE(value)
	offset := len(payload)
	payload = binary.LittleEndian.AppendUint32(payload, uint32(len(raw)/2))
	payload = binary.LittleEndian.AppendUint32(payload, 0)
	payload = binary.LittleEndian.AppendUint32(payload, uint32(len(raw)/2))
	payload = append(payload, raw...)
	for len(payload)%4 != 0 {
		payload = append(payload, 0)
	}
	return payload, offset
}

// buildLogonInfo constructs a minimally valid KERB_VALIDATION_INFO.  It
// returns the NDR payload and the offset of the first GROUP_MEMBERSHIP RID,
// which is useful for tampering tests.
func buildLogonInfo(t *testing.T, name string, groupRIDs []uint32, withHeader bool) ([]byte, int) {
	t.Helper()
	if withHeader {
		const base = ndrTypeHeaderSize + 4
		payload := make([]byte, base+logonInfoFixedSize)
		payload[0] = 1
		payload[1] = 0x10
		binary.LittleEndian.PutUint16(payload[2:], 8)
		for i := 4; i < 8; i++ {
			payload[i] = 0xcc
		}
		binary.LittleEndian.PutUint32(payload[12:16], 0)
		binary.LittleEndian.PutUint32(payload[16:20], 0x00020000)

		binary.LittleEndian.PutUint64(payload[base:], timeToFiletime(time.Date(2026, 11, 30, 4, 0, 0, 0, time.UTC)))
		binary.LittleEndian.PutUint32(payload[base+100:], 1000)
		binary.LittleEndian.PutUint32(payload[base+104:], 513)

		var nameOffset int
		payload, nameOffset = appendNDRUnicodeString(payload, name)
		putUnicodeField(payload, base+48, name, nameOffset)
		binary.LittleEndian.PutUint32(payload[base+48+4:], 0x00020004)

		groupStart := align4(len(payload))
		payload = append(payload, make([]byte, groupStart-len(payload))...)
		payload = binary.LittleEndian.AppendUint32(payload, uint32(len(groupRIDs)))
		firstRID := len(payload)
		for _, rid := range groupRIDs {
			payload = binary.LittleEndian.AppendUint32(payload, rid)
			payload = binary.LittleEndian.AppendUint32(payload, 7)
		}
		binary.LittleEndian.PutUint32(payload[base+108:], uint32(len(groupRIDs)))
		binary.LittleEndian.PutUint32(payload[base+112:], 0x00020008)

		domainName := "EXAMPLE"
		var domainOffset int
		payload, domainOffset = appendNDRUnicodeString(payload, domainName)
		putUnicodeField(payload, base+144, domainName, domainOffset)
		binary.LittleEndian.PutUint32(payload[base+144+4:], 0x0002000c)

		domainOffset = align4(len(payload))
		payload = append(payload, make([]byte, domainOffset-len(payload))...)
		payload = append(payload, domainSIDDER()...)
		binary.LittleEndian.PutUint32(payload[base+152:], 0x00020010)

		binary.LittleEndian.PutUint32(payload[8:], uint32(len(payload)-base))
		return payload, firstRID
	}

	payload := make([]byte, logonInfoFixedSize)
	binary.LittleEndian.PutUint64(payload[0:], timeToFiletime(time.Date(2026, 11, 30, 4, 0, 0, 0, time.UTC)))
	binary.LittleEndian.PutUint32(payload[100:], 1000)
	binary.LittleEndian.PutUint32(payload[104:], 513)

	var nameOffset int
	payload, nameOffset = appendNDRUnicodeString(payload, name)
	putUnicodeField(payload, 48, name, nameOffset)

	domainName := "EXAMPLE"
	var domainOffset int
	payload, domainOffset = appendNDRUnicodeString(payload, domainName)
	putUnicodeField(payload, 144, domainName, domainOffset)

	groupStart := align4(len(payload))
	payload = append(payload, make([]byte, groupStart-len(payload))...)
	payload = binary.LittleEndian.AppendUint32(payload, uint32(len(groupRIDs)))
	firstRID := len(payload)
	for _, rid := range groupRIDs {
		payload = binary.LittleEndian.AppendUint32(payload, rid)
		payload = binary.LittleEndian.AppendUint32(payload, 7)
	}
	binary.LittleEndian.PutUint32(payload[108:], uint32(len(groupRIDs)))
	binary.LittleEndian.PutUint32(payload[112:], uint32(groupStart))

	domainOffset = align4(len(payload))
	payload = append(payload, make([]byte, domainOffset-len(payload))...)
	payload = append(payload, domainSIDDER()...)
	binary.LittleEndian.PutUint32(payload[152:], uint32(domainOffset))

	return payload, firstRID
}

func buildClientInfo(t *testing.T, name string, authTime time.Time) []byte {
	t.Helper()
	nameBytes := utf16LE(name)
	out := make([]byte, 10, 10+len(nameBytes))
	binary.LittleEndian.PutUint64(out, timeToFiletime(authTime))
	binary.LittleEndian.PutUint16(out[8:], uint16(len(nameBytes)))
	return append(out, nameBytes...)
}

type pacBuildSpec struct {
	logon      []byte
	clientName string
	authTime   time.Time
	serviceKey []byte
	kdcKey     []byte
	serverAlg  PACSignatureAlgorithm
	kdcAlg     PACSignatureAlgorithm
	serverType uint32
	kdcType    uint32
}

func signatureSizeForAlg(alg PACSignatureAlgorithm) int {
	switch alg {
	case PACSignatureAlgorithmHMACSHA1_96AES128, PACSignatureAlgorithmHMACSHA1_96AES256:
		return 12
	case PACSignatureAlgorithmHMACSHA256:
		return 32
	default:
		panic("unknown algorithm")
	}
}

func checksumTypeForAlg(alg PACSignatureAlgorithm) uint32 {
	switch alg {
	case PACSignatureAlgorithmHMACSHA1_96AES128:
		return PACChecksumHMACSHA1_96_AES128
	case PACSignatureAlgorithmHMACSHA1_96AES256:
		return PACChecksumHMACSHA1_96_AES256
	case PACSignatureAlgorithmHMACSHA256:
		return PACChecksumHMACSHA256
	default:
		panic("unknown algorithm")
	}
}

func buildPAC(t *testing.T, spec pacBuildSpec) []byte {
	t.Helper()
	if spec.serverAlg == 0 {
		spec.serverAlg = PACSignatureAlgorithmHMACSHA1_96AES256
	}
	if spec.kdcAlg == 0 {
		spec.kdcAlg = PACSignatureAlgorithmHMACSHA256
	}
	if spec.serverType == 0 {
		spec.serverType = checksumTypeForAlg(spec.serverAlg)
	}
	if spec.kdcType == 0 {
		spec.kdcType = checksumTypeForAlg(spec.kdcAlg)
	}
	serverSize := signatureSizeForAlg(spec.serverAlg)
	kdcSize := signatureSizeForAlg(spec.kdcAlg)
	serverData := make([]byte, 4+serverSize)
	kdcData := make([]byte, 4+kdcSize)
	binary.LittleEndian.PutUint32(serverData, spec.serverType)
	binary.LittleEndian.PutUint32(kdcData, spec.kdcType)

	buffers := []PACInfoBuffer{
		{Type: PACInfoTypeLogonInfo, Data: spec.logon},
		{Type: PACInfoTypeClientInfo, Data: buildClientInfo(t, spec.clientName, spec.authTime)},
		{Type: PACInfoTypeServerChecksum, Data: serverData},
		{Type: PACInfoTypePrivSvrChecksum, Data: kdcData},
	}
	headerLen := 8 + len(buffers)*16
	raw := make([]byte, headerLen)
	binary.LittleEndian.PutUint32(raw[0:], uint32(len(buffers)))
	binary.LittleEndian.PutUint32(raw[4:], 0)

	offsets := make([]int, len(buffers))
	for i := range buffers {
		cursor := (len(raw) + 7) &^ 7
		raw = append(raw, make([]byte, cursor-len(raw))...)
		offsets[i] = cursor
		raw = append(raw, buffers[i].Data...)
		base := 8 + i*16
		binary.LittleEndian.PutUint32(raw[base:], buffers[i].Type)
		binary.LittleEndian.PutUint32(raw[base+4:], uint32(len(buffers[i].Data)))
		binary.LittleEndian.PutUint64(raw[base+8:], uint64(cursor))
	}

	serverSig, err := ComputePACSignature(spec.serverAlg, spec.serviceKey, raw)
	if err != nil {
		t.Fatal(err)
	}
	kdcSig, err := ComputePACSignature(spec.kdcAlg, spec.kdcKey, raw)
	if err != nil {
		t.Fatal(err)
	}
	copy(raw[offsets[2]+4:], serverSig)
	copy(raw[offsets[3]+4:], kdcSig)
	return raw
}

func resignPAC(t *testing.T, raw []byte, serviceKey, kdcKey []byte, serverAlg, kdcAlg PACSignatureAlgorithm) {
	t.Helper()
	p, err := ParsePAC(raw)
	if err != nil {
		t.Fatalf("parse before re-sign: %v", err)
	}
	var serverBuf, kdcBuf PACInfoBuffer
	for _, b := range p.Buffers {
		switch b.Type {
		case PACInfoTypeServerChecksum:
			serverBuf = b
		case PACInfoTypePrivSvrChecksum:
			kdcBuf = b
		}
	}
	canonical := p.CanonicalBytes()
	serverSig, err := ComputePACSignature(serverAlg, serviceKey, canonical)
	if err != nil {
		t.Fatal(err)
	}
	kdcSig, err := ComputePACSignature(kdcAlg, kdcKey, canonical)
	if err != nil {
		t.Fatal(err)
	}
	if len(serverSig) != int(serverBuf.Size)-4 || len(kdcSig) != int(kdcBuf.Size)-4 {
		t.Fatalf("signature size changed")
	}
	copy(raw[serverBuf.Offset+4:], serverSig)
	copy(raw[kdcBuf.Offset+4:], kdcSig)
}

func hmacSHA1Raw(key, data []byte) []byte {
	mac := hmac.New(sha1.New, key)
	_, _ = mac.Write(data)
	return mac.Sum(nil)[:12]
}

func hmacSHA256Raw(key, data []byte) []byte {
	mac := hmac.New(sha256.New, key)
	_, _ = mac.Write(data)
	return mac.Sum(nil)
}
