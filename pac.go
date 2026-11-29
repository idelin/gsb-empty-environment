package kerberos

import (
	"bytes"
	"crypto/hmac"
	"crypto/sha1"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/binary"
	"errors"
	"fmt"
	"strings"
	"time"
	"unicode/utf16"
)

// PAC_INFO_BUFFER type values from MS-PAC.
const (
	PACInfoTypeLogonInfo       uint32 = 1
	PACInfoTypeCredentialInfo  uint32 = 2
	PACInfoTypeServerChecksum  uint32 = 6
	PACInfoTypePrivSvrChecksum uint32 = 7
	PACInfoTypeClientInfo      uint32 = 10
	PACInfoTypeDeviceInfo      uint32 = 11
	PACInfoTypeTicketChecksum  uint32 = 16
)

// PAC_SIGNATURE_DATA ChecksumType values used by this package.
const (
	PACChecksumHMACSHA1_96_AES128 uint32 = 15
	PACChecksumHMACSHA1_96_AES256 uint32 = 16
	// PACChecksumHMACSHA256 is the private/application profile value used for
	// a full 32-byte HMAC-SHA256 signature.  It avoids colliding with the IANA
	// hmac-sha256-128 value (19), which this package also accepts.
	PACChecksumHMACSHA256     uint32 = 0x80000001
	PACChecksumHMACSHA256_128 uint32 = 19
)

// PACSignatureAlgorithm names supported PAC checksum constructions.
type PACSignatureAlgorithm int

const (
	PACSignatureAlgorithmUnknown PACSignatureAlgorithm = iota
	// PACSignatureAlgorithmHMACSHA1_96AES256 computes
	// HMAC-SHA1(Kc, message) and transmits the leftmost 96 bits.
	PACSignatureAlgorithmHMACSHA1_96AES256
	// PACSignatureAlgorithmHMACSHA1_96AES128 uses the same wire check as the
	// AES256 form but is intended for an AES128 checksum key.
	PACSignatureAlgorithmHMACSHA1_96AES128
	// PACSignatureAlgorithmHMACSHA256 computes HMAC-SHA256.  Verification
	// accepts either a 16-byte RFC 8009-style truncation or the full digest.
	PACSignatureAlgorithmHMACSHA256
)

var (
	ErrPAC           = errors.New("kerberos: invalid PAC")
	ErrPACBuffer     = errors.New("kerberos: invalid PAC buffer directory")
	ErrPACSignature  = errors.New("kerberos: PAC signature verification failed")
	ErrPACClientInfo = errors.New("kerberos: invalid PAC CLIENT_INFO")
)

// PACInfoBuffer describes one PAC_INFO_BUFFER entry and its exact payload.
type PACInfoBuffer struct {
	Type   uint32
	Size   uint32
	Offset uint64
	Data   []byte
}

// PACSignature is the payload of PAC_SIGNATURE_DATA.
type PACSignature struct {
	ChecksumType uint32
	Signature    []byte
}

// PACClientInfo is the parsed PAC_CLIENT_INFO (Type 10) buffer.
type PACClientInfo struct {
	ClientID time.Time
	Name     string
	Raw      []byte
}

// PAC is a parsed and structurally checked MS-PAC PACTYPE.
type PAC struct {
	Raw                []byte
	Version            uint32
	Buffers            []PACInfoBuffer
	LogonInfo          *LogonInfo
	ClientInfo         *PACClientInfo
	ServerChecksum     *PACSignature
	KDCPrivSvrChecksum *PACSignature

	serverSignatureOffset int
	kdcSignatureOffset    int
}

// ParsePAC parses a bare PACTYPE byte stream.  It requires LOGON_INFO,
// CLIENT_INFO, SERVER_CHECKSUM, and PRIVSVR_CHECKSUM to be present exactly
// once, but it does not verify the cryptographic signatures; call Verify.
func ParsePAC(data []byte) (*PAC, error) {
	raw := bytes.Clone(data)
	if len(raw) < 8 {
		return nil, fmt.Errorf("%w: truncated PACTYPE header", ErrPAC)
	}
	count := binary.LittleEndian.Uint32(raw[0:4])
	version := binary.LittleEndian.Uint32(raw[4:8])
	if version != 0 {
		return nil, fmt.Errorf("%w: unsupported PACTYPE Version %d", ErrPAC, version)
	}
	if count == 0 {
		return nil, fmt.Errorf("%w: PACTYPE has no buffers", ErrPAC)
	}
	if count > uint32((len(raw)-8)/16) || count > 65535 {
		return nil, fmt.Errorf("%w: PACTYPE buffer count %d is inconsistent with size", ErrPACBuffer, count)
	}
	headerLen := 8 + int(count)*16
	if headerLen > len(raw) {
		return nil, fmt.Errorf("%w: truncated PAC_INFO_BUFFER directory", ErrPACBuffer)
	}

	p := &PAC{Raw: raw, Version: version}
	seenTypes := make(map[uint32]struct{}, count)
	for i := uint32(0); i < count; i++ {
		base := 8 + int(i)*16
		typ := binary.LittleEndian.Uint32(raw[base : base+4])
		size := binary.LittleEndian.Uint32(raw[base+4 : base+8])
		offset := binary.LittleEndian.Uint64(raw[base+8 : base+16])

		if _, exists := seenTypes[typ]; exists {
			return nil, fmt.Errorf("%w: duplicate PAC_INFO_BUFFER type %d", ErrPACBuffer, typ)
		}
		seenTypes[typ] = struct{}{}
		if size == 0 {
			return nil, fmt.Errorf("%w: zero-sized PAC_INFO_BUFFER type %d", ErrPACBuffer, typ)
		}
		if offset%8 != 0 {
			return nil, fmt.Errorf("%w: buffer type %d offset %d is not 8-byte aligned", ErrPACBuffer, typ, offset)
		}
		if offset < uint64(headerLen) {
			return nil, fmt.Errorf("%w: buffer type %d starts inside PAC header", ErrPACBuffer, typ)
		}
		if offset > uint64(len(raw)) || uint64(size) > uint64(len(raw))-offset {
			return nil, fmt.Errorf("%w: buffer type %d exceeds PAC data", ErrPACBuffer, typ)
		}
		end := offset + uint64(size)
		for _, prior := range p.Buffers {
			priorEnd := prior.Offset + uint64(prior.Size)
			if offset < priorEnd && prior.Offset < end {
				return nil, fmt.Errorf("%w: buffer type %d overlaps type %d", ErrPACBuffer, typ, prior.Type)
			}
		}

		payload := bytes.Clone(raw[int(offset):int(end)])
		p.Buffers = append(p.Buffers, PACInfoBuffer{
			Type:   typ,
			Size:   size,
			Offset: offset,
			Data:   payload,
		})
	}

	logon, err := requiredPACBuffer(p, PACInfoTypeLogonInfo)
	if err != nil {
		return nil, err
	}
	client, err := requiredPACBuffer(p, PACInfoTypeClientInfo)
	if err != nil {
		return nil, err
	}
	server, err := requiredPACBuffer(p, PACInfoTypeServerChecksum)
	if err != nil {
		return nil, err
	}
	kdc, err := requiredPACBuffer(p, PACInfoTypePrivSvrChecksum)
	if err != nil {
		return nil, err
	}

	p.LogonInfo, err = ParseLogonInfo(logon.Data)
	if err != nil {
		return nil, err
	}
	p.ClientInfo, err = ParsePACClientInfo(client.Data)
	if err != nil {
		return nil, err
	}
	p.ServerChecksum, err = parsePACSignature(server.Data)
	if err != nil {
		return nil, fmt.Errorf("%w: SERVER_CHECKSUM: %v", ErrPACSignature, err)
	}
	p.KDCPrivSvrChecksum, err = parsePACSignature(kdc.Data)
	if err != nil {
		return nil, fmt.Errorf("%w: PRIVSVR_CHECKSUM: %v", ErrPACSignature, err)
	}
	p.serverSignatureOffset = int(server.Offset) + 4
	p.kdcSignatureOffset = int(kdc.Offset) + 4
	return p, nil
}

func requiredPACBuffer(p *PAC, typ uint32) (PACInfoBuffer, error) {
	for _, b := range p.Buffers {
		if b.Type == typ {
			return b, nil
		}
	}
	return PACInfoBuffer{}, fmt.Errorf("%w: missing required PAC_INFO_BUFFER type %d", ErrPAC, typ)
}

func parsePACSignature(data []byte) (*PACSignature, error) {
	if len(data) <= 4 {
		return nil, fmt.Errorf("truncated PAC_SIGNATURE_DATA")
	}
	checksumType := binary.LittleEndian.Uint32(data[0:4])
	return &PACSignature{
		ChecksumType: checksumType,
		Signature:    bytes.Clone(data[4:]),
	}, nil
}

// ParsePACClientInfo parses one PAC_CLIENT_INFO payload (without the outer
// PAC_INFO_BUFFER directory).
func ParsePACClientInfo(data []byte) (*PACClientInfo, error) {
	if len(data) < 10 {
		return nil, fmt.Errorf("%w: truncated ClientId/NameLength", ErrPACClientInfo)
	}
	clientID := filetimeToTime(binary.LittleEndian.Uint64(data[0:8]))
	nameLen := int(binary.LittleEndian.Uint16(data[8:10]))
	if nameLen == 0 {
		return nil, fmt.Errorf("%w: empty client name", ErrPACClientInfo)
	}
	if nameLen%2 != 0 {
		return nil, fmt.Errorf("%w: odd UTF-16 name length", ErrPACClientInfo)
	}
	if len(data) < 10+nameLen {
		return nil, fmt.Errorf("%w: truncated UTF-16 name", ErrPACClientInfo)
	}
	extra := data[10+nameLen:]
	if len(extra) > 7 {
		return nil, fmt.Errorf("%w: excess trailing bytes", ErrPACClientInfo)
	}
	for _, b := range extra {
		if b != 0 {
			return nil, fmt.Errorf("%w: nonzero trailing padding", ErrPACClientInfo)
		}
	}

	units := make([]uint16, nameLen/2)
	for i := range units {
		units[i] = binary.LittleEndian.Uint16(data[10+i*2 : 12+i*2])
	}
	name := string(utf16.Decode(units))
	if err := validateKerberosString(name); err != nil {
		return nil, fmt.Errorf("%w: %v", ErrPACClientInfo, err)
	}
	return &PACClientInfo{
		ClientID: clientID,
		Name:     name,
		Raw:      bytes.Clone(data),
	}, nil
}

func filetimeToTime(ft uint64) time.Time {
	const filetimeEpochOffset = uint64(116444736000000000)
	if ft < filetimeEpochOffset {
		delta := int64(filetimeEpochOffset - ft)
		return time.Unix(-delta/10_000_000, -(delta%10_000_000)*100).UTC()
	}
	ticks := ft - filetimeEpochOffset
	return time.Unix(int64(ticks/10_000_000), int64(ticks%10_000_000)*100).UTC()
}

func timeToFiletime(t time.Time) uint64 {
	const filetimeEpochOffset = int64(11644473600)
	seconds := t.UTC().Unix()
	if seconds < -filetimeEpochOffset {
		return 0
	}
	return uint64(seconds+filetimeEpochOffset)*10_000_000 + uint64(t.UTC().Nanosecond()/100)
}

// ExtractPAC locates exactly one AD-WIN2K-PAC inside an authorization-data
// vector, recursively expanding AD-IF-RELEVANT values.
func ExtractPAC(entries []AuthorizationDataEntry) ([]byte, error) {
	var found []byte
	var walk func([]AuthorizationDataEntry, int) error
	walk = func(list []AuthorizationDataEntry, depth int) error {
		if depth > 8 {
			return fmt.Errorf("%w: AD-IF-RELEVANT nesting is too deep", ErrPAC)
		}
		for _, entry := range list {
			switch entry.ADType {
			case ADWin2KPAC:
				if found != nil {
					return fmt.Errorf("%w: multiple AD-WIN2K-PAC values", ErrPAC)
				}
				if len(entry.ADData) == 0 {
					return fmt.Errorf("%w: empty AD-WIN2K-PAC", ErrPAC)
				}
				found = bytes.Clone(entry.ADData)
			case ADIfRelevant:
				nested, err := ParseAuthorizationData(entry.ADData)
				if err != nil {
					return fmt.Errorf("%w: malformed AD-IF-RELEVANT: %v", ErrPAC, err)
				}
				if err := walk(nested, depth+1); err != nil {
					return err
				}
			}
		}
		return nil
	}
	if err := walk(entries, 0); err != nil {
		return nil, err
	}
	if found == nil {
		return nil, fmt.Errorf("%w: AD-WIN2K-PAC not found", ErrPAC)
	}
	return found, nil
}

// PAC extracts the PAC carried in EncTicketPart authorization-data.
func (t *EncTicketPart) PAC() ([]byte, error) {
	if t == nil {
		return nil, fmt.Errorf("%w: nil EncTicketPart", ErrInvalidTicket)
	}
	return ExtractPAC(t.AuthorizationData)
}

// CanonicalBytes returns a copy of the PAC with the values of both
// PAC_SIGNATURE_DATA structures zeroed.  The four-byte checksum type fields
// remain intact, matching MS-PAC's signing input.
func (p *PAC) CanonicalBytes() []byte {
	if p == nil || len(p.Raw) == 0 {
		return nil
	}
	canonical := bytes.Clone(p.Raw)
	if p.ServerChecksum != nil {
		start := p.serverSignatureOffset
		end := start + len(p.ServerChecksum.Signature)
		if start >= 0 && end <= len(canonical) {
			clear(canonical[start:end])
		}
	}
	if p.KDCPrivSvrChecksum != nil {
		start := p.kdcSignatureOffset
		end := start + len(p.KDCPrivSvrChecksum.Signature)
		if start >= 0 && end <= len(canonical) {
			clear(canonical[start:end])
		}
	}
	return canonical
}

// ComputePACSignature computes a direct PAC checksum over the supplied
// canonical bytes.  Keys passed here are the checksum keys Kc; callers that
// possess long-term Kerberos keys must derive Kc for key usage 17 first.
func ComputePACSignature(algorithm PACSignatureAlgorithm, key, data []byte) ([]byte, error) {
	if len(key) == 0 {
		return nil, fmt.Errorf("%w: empty PAC checksum key", ErrPACSignature)
	}
	switch algorithm {
	case PACSignatureAlgorithmHMACSHA1_96AES128, PACSignatureAlgorithmHMACSHA1_96AES256:
		mac := hmac.New(sha1.New, key)
		_, _ = mac.Write(data)
		return mac.Sum(nil)[:12], nil
	case PACSignatureAlgorithmHMACSHA256:
		mac := hmac.New(sha256.New, key)
		_, _ = mac.Write(data)
		return mac.Sum(nil), nil
	default:
		return nil, fmt.Errorf("%w: unsupported PAC signature algorithm", ErrPACSignature)
	}
}

func signatureSpec(checksumType uint32) (PACSignatureAlgorithm, int, error) {
	switch checksumType {
	case PACChecksumHMACSHA1_96_AES128:
		return PACSignatureAlgorithmHMACSHA1_96AES128, 12, nil
	case PACChecksumHMACSHA1_96_AES256:
		return PACSignatureAlgorithmHMACSHA1_96AES256, 12, nil
	case 18:
		// Application compatibility profile: full HMAC-SHA256.
		return PACSignatureAlgorithmHMACSHA256, 32, nil
	case PACChecksumHMACSHA256_128:
		// RFC 8009 hmac-sha256-128.  A full 32-byte digest is accepted too.
		return PACSignatureAlgorithmHMACSHA256, -1, nil
	case PACChecksumHMACSHA256:
		return PACSignatureAlgorithmHMACSHA256, 32, nil
	default:
		return PACSignatureAlgorithmUnknown, 0, fmt.Errorf("%w: unsupported PAC checksum type %d", ErrPACSignature, checksumType)
	}
}

func expectedSignatureLength(checksumType uint32, actual int) (PACSignatureAlgorithm, error) {
	algorithm, size, err := signatureSpec(checksumType)
	if err != nil {
		return PACSignatureAlgorithmUnknown, err
	}
	if size >= 0 {
		if actual != size {
			return PACSignatureAlgorithmUnknown, fmt.Errorf("%w: checksum type %d requires %d bytes, got %d", ErrPACSignature, checksumType, size, actual)
		}
	} else if actual != 16 && actual != 32 {
		return PACSignatureAlgorithmUnknown, fmt.Errorf("%w: checksum type %d requires 16 or 32 bytes, got %d", ErrPACSignature, checksumType, actual)
	}
	return algorithm, nil
}

// PACVerifyOptions supplies the keys needed for PAC double-signature checks.
// ServiceKey and KDCKey are checksum keys (Kc for key usage 17).
type PACVerifyOptions struct {
	ServiceKey []byte
	KDCKey     []byte
	// ServiceAlgorithm and KDCAlgorithm are optional overrides.  When zero,
	// the algorithm is selected from the checksum type in each signature.
	ServiceAlgorithm PACSignatureAlgorithm
	KDCAlgorithm     PACSignatureAlgorithm
	// ExpectedClientName optionally overrides the first component of the
	// principal used for CLIENT_INFO name matching.
	ExpectedClientName string
	// ExpectedClientRealm, when set, allows CLIENT_INFO names in the form
	// name@REALM to match.
	ExpectedClientRealm string
}

// VerifyPAC parses a PAC, binds CLIENT_INFO to authtime and the client
// principal, and verifies both server and KDC signatures.
func VerifyPAC(data []byte, authTime time.Time, principal PrincipalName, opts PACVerifyOptions) (*PAC, error) {
	p, err := ParsePAC(data)
	if err != nil {
		return nil, err
	}
	if err := p.Verify(authTime, principal, opts); err != nil {
		return nil, err
	}
	return p, nil
}

// Verify checks the CLIENT_INFO binding and both PAC signatures.  Both keys
// are mandatory: a valid server signature without a valid KDC signature is a
// silver-ticket indicator, not a successful verification.
func (p *PAC) Verify(authTime time.Time, principal PrincipalName, opts PACVerifyOptions) error {
	if p == nil || p.LogonInfo == nil || p.ClientInfo == nil ||
		p.ServerChecksum == nil || p.KDCPrivSvrChecksum == nil {
		return fmt.Errorf("%w: incomplete parsed PAC", ErrPAC)
	}
	if len(opts.ServiceKey) == 0 {
		return fmt.Errorf("%w: missing service key", ErrPACSignature)
	}
	if len(opts.KDCKey) == 0 {
		return fmt.Errorf("%w: missing KDC key", ErrPACSignature)
	}
	if authTime.IsZero() {
		return fmt.Errorf("%w: zero authtime", ErrPACClientInfo)
	}

	expectedName := opts.ExpectedClientName
	if expectedName == "" {
		if len(principal.NameString) == 0 {
			return fmt.Errorf("%w: missing expected client principal", ErrPACClientInfo)
		}
		expectedName = principal.NameString[0]
	}
	if err := validateKerberosString(expectedName); err != nil {
		return fmt.Errorf("%w: expected client name: %v", ErrPACClientInfo, err)
	}

	if p.ClientInfo.ClientID.Unix() != authTime.UTC().Unix() {
		return fmt.Errorf("%w: ClientId %s does not match authtime %s", ErrPACClientInfo,
			p.ClientInfo.ClientID.Format(time.RFC3339Nano), authTime.UTC().Format(time.RFC3339Nano))
	}
	if !clientNameMatches(p.ClientInfo.Name, expectedName, opts.ExpectedClientRealm, principal) {
		return fmt.Errorf("%w: CLIENT_INFO name %q does not match principal %q", ErrPACClientInfo,
			p.ClientInfo.Name, principal.FullName(""))
	}

	canonical := p.CanonicalBytes()
	if err := verifyOnePACSignature("SERVER_CHECKSUM", p.ServerChecksum, opts.ServiceKey, opts.ServiceAlgorithm, canonical); err != nil {
		return err
	}
	if err := verifyOnePACSignature("PRIVSVR_CHECKSUM", p.KDCPrivSvrChecksum, opts.KDCKey, opts.KDCAlgorithm, canonical); err != nil {
		// MS-PAC also defines the KDC signature as a counter-signature over
		// the server signature.  Accepting that standard alternative does not
		// weaken the bind: a silver-ticket author who re-signs a modified PAC
		// still cannot produce the KDC-keyed counter-signature.
		if counterErr := verifyOnePACSignature("PRIVSVR_CHECKSUM", p.KDCPrivSvrChecksum, opts.KDCKey, opts.KDCAlgorithm, p.ServerChecksum.Signature); counterErr != nil {
			return err
		}
	}
	return nil
}

func clientNameMatches(actual, expected, realm string, principal PrincipalName) bool {
	candidates := []string{expected}
	if len(principal.NameString) > 0 {
		candidates = append(candidates, principal.String())
	}
	if realm != "" {
		candidates = append(candidates, expected+"@"+realm, principal.String()+"@"+realm)
	}
	for _, candidate := range candidates {
		if strings.EqualFold(actual, candidate) {
			return true
		}
	}
	return false
}

func verifyOnePACSignature(label string, signature *PACSignature, key []byte, override PACSignatureAlgorithm, canonical []byte) error {
	if signature == nil {
		return fmt.Errorf("%w: %s missing", ErrPACSignature, label)
	}
	algorithm, err := expectedSignatureLength(signature.ChecksumType, len(signature.Signature))
	if err != nil {
		return fmt.Errorf("%w: %s: %v", ErrPACSignature, label, err)
	}
	if override != PACSignatureAlgorithmUnknown {
		if override != algorithm && !(override == PACSignatureAlgorithmHMACSHA1_96AES256 && algorithm == PACSignatureAlgorithmHMACSHA1_96AES128) &&
			!(override == PACSignatureAlgorithmHMACSHA1_96AES128 && algorithm == PACSignatureAlgorithmHMACSHA1_96AES256) {
			return fmt.Errorf("%w: %s algorithm override does not match checksum type", ErrPACSignature, label)
		}
		algorithm = override
	}
	keys := [][]byte{key}
	var derived []byte
	switch {
	case algorithm == PACSignatureAlgorithmHMACSHA1_96AES256 &&
		signature.ChecksumType == PACChecksumHMACSHA1_96_AES256 && len(key) == 32:
		derived, _ = DeriveKerberosChecksumKey(ETypeAES256CTSHMACSHA1, key, KeyUsagePACChecksum)
	case algorithm == PACSignatureAlgorithmHMACSHA1_96AES128 &&
		signature.ChecksumType == PACChecksumHMACSHA1_96_AES128 && len(key) == 16:
		derived, _ = DeriveKerberosChecksumKey(ETypeAES128CTSHMACSHA1, key, KeyUsagePACChecksum)
	case algorithm == PACSignatureAlgorithmHMACSHA256 &&
		signature.ChecksumType == PACChecksumHMACSHA256_128 && len(key) == 16:
		derived, _ = DeriveKerberosChecksumKey(ETypeAES128CTSHMACSHA256, key, KeyUsagePACChecksum)
	}
	if derived != nil && !bytes.Equal(derived, key) {
		keys = append(keys, derived)
	}

	for _, candidateKey := range keys {
		computed, err := ComputePACSignature(algorithm, candidateKey, canonical)
		if err != nil {
			return err
		}
		if algorithm == PACSignatureAlgorithmHMACSHA256 && len(signature.Signature) == 16 {
			computed = computed[:16]
		}
		if len(computed) == len(signature.Signature) &&
			subtle.ConstantTimeCompare(computed, signature.Signature) == 1 {
			return nil
		}
	}
	return fmt.Errorf("%w: %s HMAC mismatch", ErrPACSignature, label)
}
