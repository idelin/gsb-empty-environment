package kerberos

import (
	"bytes"
	"fmt"
	"time"
)

func isKnownEType(etype int32) bool {
	_, ok := knownETypes[etype]
	return ok
}

func appSequence(data []byte, application int) (derValue, []byte, error) {
	root, n, err := readDERValue(data)
	if err != nil {
		return derValue{}, nil, err
	}
	if n != len(data) {
		return derValue{}, nil, fmt.Errorf("%w: %d byte(s) after APPLICATION %d", ErrTrailingData, len(data)-n, application)
	}
	want := byte(0x60 | application)
	if root.tag != want {
		return derValue{}, nil, derError("unexpected APPLICATION tag 0x%02x, want 0x%02x", root.tag, want)
	}
	inner, err := readOneDER(root.content, tagSequence)
	if err != nil {
		return derValue{}, nil, fmt.Errorf("%w: APPLICATION %d does not wrap a SEQUENCE: %w", ErrDER, application, err)
	}
	return inner, bytes.Clone(data), nil
}

func parseRealmValue(v derValue) (string, error) {
	realm, err := parseGeneralString(v)
	if err != nil {
		return "", err
	}
	if err := validateKerberosString(realm); err != nil {
		return "", fmt.Errorf("%w: realm: %v", ErrInvalidPrincipal, err)
	}
	return realm, nil
}

func parsePrincipalValue(v derValue) (PrincipalName, error) {
	if v.tag != tagSequence {
		return PrincipalName{}, derError("PrincipalName is not a SEQUENCE")
	}
	fields, err := readContextFields(v.content, 1)
	if err != nil {
		return PrincipalName{}, err
	}
	m := fieldMap(fields)
	if err := requireFields(m, 0, 1); err != nil {
		return PrincipalName{}, err
	}

	nameType, err := parseInt32(innerValue(m, 0))
	if err != nil {
		return PrincipalName{}, err
	}
	components, err := readOneDER(m[1].content, tagSequence)
	if err != nil {
		return PrincipalName{}, derError("PrincipalName.name-string is not a SEQUENCE: %v", err)
	}

	var names []string
	body := components.content
	for len(body) > 0 {
		component, n, err := readDERValue(body)
		if err != nil {
			return PrincipalName{}, err
		}
		name, err := parseGeneralString(component)
		if err != nil {
			return PrincipalName{}, err
		}
		names = append(names, name)
		body = body[n:]
	}
	p := PrincipalName{NameType: nameType, NameString: names}
	if err := p.validate("PrincipalName"); err != nil {
		return PrincipalName{}, err
	}
	return p, nil
}

func parseKeyValue(v derValue) (EncryptionKey, error) {
	if v.tag != tagSequence {
		return EncryptionKey{}, derError("EncryptionKey is not a SEQUENCE")
	}
	fields, err := readContextFields(v.content, 1)
	if err != nil {
		return EncryptionKey{}, err
	}
	m := fieldMap(fields)
	if err := requireFields(m, 0, 1); err != nil {
		return EncryptionKey{}, err
	}
	keyType, err := parseInt32(innerValue(m, 0))
	if err != nil {
		return EncryptionKey{}, err
	}
	if !isKnownEType(keyType) {
		return EncryptionKey{}, fmt.Errorf("%w: key type %d", ErrInvalidEType, keyType)
	}
	value, err := parseOctetString(innerValue(m, 1))
	if err != nil {
		return EncryptionKey{}, err
	}
	if len(value) == 0 {
		return EncryptionKey{}, derError("empty EncryptionKey.keyvalue")
	}
	return EncryptionKey{KeyType: keyType, KeyValue: bytes.Clone(value)}, nil
}

func parseEncryptedDataValue(v derValue) (EncryptedData, error) {
	if v.tag != tagSequence {
		return EncryptedData{}, derError("EncryptedData is not a SEQUENCE")
	}
	fields, err := readContextFields(v.content, 2)
	if err != nil {
		return EncryptedData{}, err
	}
	m := fieldMap(fields)
	if err := requireFields(m, 0, 2); err != nil {
		return EncryptedData{}, err
	}
	etype, err := parseInt32(innerValue(m, 0))
	if err != nil {
		return EncryptedData{}, err
	}
	if !isKnownEType(etype) {
		return EncryptedData{}, fmt.Errorf("%w: encrypted-data etype %d", ErrInvalidEType, etype)
	}
	result := EncryptedData{EType: etype}
	if f, ok := m[1]; ok {
		kvno, err := parseUInt32(innerValue(m, f.tag))
		if err != nil {
			return EncryptedData{}, err
		}
		result.KVNO = kvno
		result.HasKVNO = true
	}
	cipher, err := parseOctetString(innerValue(m, 2))
	if err != nil {
		return EncryptedData{}, err
	}
	if len(cipher) == 0 {
		return EncryptedData{}, derError("empty EncryptedData.cipher")
	}
	result.Cipher = bytes.Clone(cipher)
	return result, nil
}

func parseTransitedValue(v derValue) (TransitedEncoding, error) {
	if v.tag != tagSequence {
		return TransitedEncoding{}, derError("TransitedEncoding is not a SEQUENCE")
	}
	fields, err := readContextFields(v.content, 1)
	if err != nil {
		return TransitedEncoding{}, err
	}
	m := fieldMap(fields)
	if err := requireFields(m, 0, 1); err != nil {
		return TransitedEncoding{}, err
	}
	trType, err := parseInt32(innerValue(m, 0))
	if err != nil {
		return TransitedEncoding{}, err
	}
	contents, err := parseOctetString(innerValue(m, 1))
	if err != nil {
		return TransitedEncoding{}, err
	}
	return TransitedEncoding{TrType: trType, Contents: bytes.Clone(contents)}, nil
}

func parseHostAddressesValue(v derValue) ([]HostAddress, error) {
	if v.tag != tagSequence {
		return nil, derError("HostAddresses is not a SEQUENCE")
	}
	var result []HostAddress
	body := v.content
	for len(body) > 0 {
		entry, n, err := readDERValue(body)
		if err != nil {
			return nil, err
		}
		if entry.tag != tagSequence {
			return nil, derError("HostAddress is not a SEQUENCE")
		}
		fields, err := readContextFields(entry.content, 1)
		if err != nil {
			return nil, err
		}
		m := fieldMap(fields)
		if err := requireFields(m, 0, 1); err != nil {
			return nil, err
		}
		addrType, err := parseInt32(innerValue(m, 0))
		if err != nil {
			return nil, err
		}
		address, err := parseOctetString(innerValue(m, 1))
		if err != nil {
			return nil, err
		}
		result = append(result, HostAddress{AddrType: addrType, Address: bytes.Clone(address)})
		body = body[n:]
	}
	return result, nil
}

func parseAuthorizationDataContent(body []byte) ([]AuthorizationDataEntry, error) {
	var result []AuthorizationDataEntry
	for len(body) > 0 {
		entry, n, err := readDERValue(body)
		if err != nil {
			return nil, err
		}
		if entry.tag != tagSequence {
			return nil, derError("AuthorizationData entry is not a SEQUENCE")
		}
		fields, err := readContextFields(entry.content, 1)
		if err != nil {
			return nil, err
		}
		m := fieldMap(fields)
		if err := requireFields(m, 0, 1); err != nil {
			return nil, err
		}
		adType, err := parseInt32(innerValue(m, 0))
		if err != nil {
			return nil, err
		}
		if adType < 0 {
			return nil, derError("negative authorization-data type")
		}
		data, err := parseOctetString(innerValue(m, 1))
		if err != nil {
			return nil, err
		}
		result = append(result, AuthorizationDataEntry{ADType: adType, ADData: bytes.Clone(data)})
		body = body[n:]
	}
	return result, nil
}

// ParseAuthorizationData parses a complete RFC 4120 AuthorizationData value.
func ParseAuthorizationData(der []byte) ([]AuthorizationDataEntry, error) {
	v, err := readOneDER(der, tagSequence)
	if err != nil {
		return nil, err
	}
	return parseAuthorizationDataContent(v.content)
}

func parsePADataValue(v derValue) (PAData, error) {
	if v.tag != tagSequence {
		return PAData{}, derError("PA-DATA is not a SEQUENCE")
	}
	fields, err := readContextFields(v.content, 1)
	if err != nil {
		return PAData{}, err
	}
	m := fieldMap(fields)
	if err := requireFields(m, 0, 1); err != nil {
		return PAData{}, err
	}
	paType, err := parseInt32(innerValue(m, 0))
	if err != nil {
		return PAData{}, err
	}
	value, err := parseOctetString(innerValue(m, 1))
	if err != nil {
		return PAData{}, err
	}
	return PAData{PADataType: paType, PADataValue: bytes.Clone(value)}, nil
}

func parsePADataSequence(v derValue) ([]PAData, error) {
	if v.tag != tagSequence {
		return nil, derError("PA-DATA list is not a SEQUENCE")
	}
	var result []PAData
	body := v.content
	for len(body) > 0 {
		entry, n, err := readDERValue(body)
		if err != nil {
			return nil, err
		}
		pa, err := parsePADataValue(entry)
		if err != nil {
			return nil, err
		}
		result = append(result, pa)
		body = body[n:]
	}
	return result, nil
}

func parseKerberosTimeValue(v derValue) (timeValue, error) {
	text, err := parseGeneralString(v)
	if err != nil {
		return timeValue{}, err
	}
	t, err := ParseKerberosTime(text)
	if err != nil {
		return timeValue{}, err
	}
	return timeValue{t}, nil
}

// timeValue keeps the private parser readable without exposing implementation
// details in the public API.
type timeValue struct {
	time.Time
}

func parseTicketApplication(data []byte) (Ticket, error) {
	inner, raw, err := appSequence(data, ApplicationTicket)
	if err != nil {
		return Ticket{}, err
	}
	fields, err := readContextFields(inner.content, 3)
	if err != nil {
		return Ticket{}, err
	}
	m := fieldMap(fields)
	if err := requireFields(m, 0, 1, 2, 3); err != nil {
		return Ticket{}, err
	}
	tktVNO, err := parseInt32(innerValue(m, 0))
	if err != nil {
		return Ticket{}, err
	}
	if tktVNO != 5 {
		return Ticket{}, fmt.Errorf("%w: Ticket tkt-vno is %d, want 5", ErrInvalidTicket, tktVNO)
	}
	realm, err := parseRealmValue(innerValue(m, 1))
	if err != nil {
		return Ticket{}, err
	}
	sname, err := parsePrincipalValue(innerValue(m, 2))
	if err != nil {
		return Ticket{}, err
	}
	encPart, err := parseEncryptedDataValue(innerValue(m, 3))
	if err != nil {
		return Ticket{}, err
	}
	return Ticket{TktVNO: tktVNO, Realm: realm, SName: sname, EncPart: encPart, Raw: raw}, nil
}

// ParseTicket parses a complete RFC 4120 Ticket ([APPLICATION 1]).
func ParseTicket(der []byte) (*Ticket, error) {
	t, err := parseTicketApplication(bytes.Clone(der))
	if err != nil {
		return nil, err
	}
	return &t, nil
}

func parseKDCReply(data []byte, expectedApplication int, expectedMessageType int32) (*KDCReply, error) {
	inner, raw, err := appSequence(data, expectedApplication)
	if err != nil {
		return nil, err
	}
	fields, err := readContextFields(inner.content, 6)
	if err != nil {
		return nil, err
	}
	m := fieldMap(fields)
	if err := requireFields(m, 0, 1, 3, 4, 5, 6); err != nil {
		return nil, err
	}
	pvno, err := parseInt32(innerValue(m, 0))
	if err != nil {
		return nil, err
	}
	if pvno != 5 {
		return nil, fmt.Errorf("%w: pvno is %d, want 5", ErrInvalidMessage, pvno)
	}
	msgType, err := parseInt32(innerValue(m, 1))
	if err != nil {
		return nil, err
	}
	if msgType != expectedMessageType {
		return nil, fmt.Errorf("%w: msg-type is %d, want %d", ErrInvalidMessage, msgType, expectedMessageType)
	}

	reply := &KDCReply{Pvno: pvno, MsgType: msgType, Raw: raw}
	if f, ok := m[2]; ok {
		padata, err := parsePADataSequence(innerValue(m, f.tag))
		if err != nil {
			return nil, err
		}
		reply.PAData = padata
	}
	realm, err := parseRealmValue(innerValue(m, 3))
	if err != nil {
		return nil, err
	}
	cname, err := parsePrincipalValue(innerValue(m, 4))
	if err != nil {
		return nil, err
	}
	ticket, err := parseTicketApplication(innerValue(m, 5).raw)
	if err != nil {
		return nil, err
	}
	encPart, err := parseEncryptedDataValue(innerValue(m, 6))
	if err != nil {
		return nil, err
	}
	reply.CRealm = realm
	reply.CName = cname
	reply.Ticket = ticket
	reply.EncPart = encPart
	return reply, nil
}

// ParseKDCReply parses an AS-REP or TGS-REP and verifies its APPLICATION and
// msg-type pairing.
func ParseKDCReply(der []byte) (*KDCReply, error) {
	data := bytes.Clone(der)
	root, n, err := readDERValue(data)
	if err != nil {
		return nil, err
	}
	if n != len(data) {
		return nil, fmt.Errorf("%w: %d byte(s) after KDC reply", ErrTrailingData, len(data)-n)
	}
	switch root.tag {
	case byte(0x60 | ApplicationASReply):
		return parseKDCReply(data, ApplicationASReply, MessageTypeASReply)
	case byte(0x60 | ApplicationTGSReply):
		return parseKDCReply(data, ApplicationTGSReply, MessageTypeTGSReply)
	default:
		return nil, derError("unexpected KDC reply APPLICATION tag 0x%02x", root.tag)
	}
}

// ParseASREP parses an AS-REP (APPLICATION 11).
func ParseASREP(der []byte) (*KDCReply, error) {
	return parseKDCReply(bytes.Clone(der), ApplicationASReply, MessageTypeASReply)
}

// ParseASRep is an alias for ParseASREP.
func ParseASRep(der []byte) (*KDCReply, error) { return ParseASREP(der) }

// ParseASReply is an alias for ParseASREP.
func ParseASReply(der []byte) (*KDCReply, error) { return ParseASREP(der) }

// ParseTGSREP parses a TGS-REP (APPLICATION 13).
func ParseTGSREP(der []byte) (*KDCReply, error) {
	return parseKDCReply(bytes.Clone(der), ApplicationTGSReply, MessageTypeTGSReply)
}

// ParseTGSRep is an alias for ParseTGSREP.
func ParseTGSRep(der []byte) (*KDCReply, error) { return ParseTGSREP(der) }

// ParseTGSReply is an alias for ParseTGSREP.
func ParseTGSReply(der []byte) (*KDCReply, error) { return ParseTGSREP(der) }

func parseEncTicketPart(data []byte) (*EncTicketPart, error) {
	inner, raw, err := appSequence(data, ApplicationEncTicketPart)
	if err != nil {
		return nil, err
	}
	fields, err := readContextFields(inner.content, 10)
	if err != nil {
		return nil, err
	}
	m := fieldMap(fields)
	if err := requireFields(m, 0, 1, 2, 3, 4, 5, 7); err != nil {
		return nil, err
	}
	flags, err := parseBitString32(innerValue(m, 0))
	if err != nil {
		return nil, err
	}
	key, err := parseKeyValue(innerValue(m, 1))
	if err != nil {
		return nil, err
	}
	crealm, err := parseRealmValue(innerValue(m, 2))
	if err != nil {
		return nil, err
	}
	cname, err := parsePrincipalValue(innerValue(m, 3))
	if err != nil {
		return nil, err
	}
	transited, err := parseTransitedValue(innerValue(m, 4))
	if err != nil {
		return nil, err
	}
	authTime, err := parseKerberosTimeValue(innerValue(m, 5))
	if err != nil {
		return nil, err
	}
	endTime, err := parseKerberosTimeValue(innerValue(m, 7))
	if err != nil {
		return nil, err
	}
	result := &EncTicketPart{
		Flags:     TicketFlags(flags),
		Key:       key,
		CRealm:    crealm,
		CName:     cname,
		Transited: transited,
		AuthTime:  authTime.Time,
		EndTime:   endTime.Time,
		Raw:       raw,
	}
	if f, ok := m[6]; ok {
		start, err := parseKerberosTimeValue(innerValue(m, f.tag))
		if err != nil {
			return nil, err
		}
		result.StartTime = &start.Time
	}
	if f, ok := m[8]; ok {
		renew, err := parseKerberosTimeValue(innerValue(m, f.tag))
		if err != nil {
			return nil, err
		}
		result.RenewTill = &renew.Time
	}
	if f, ok := m[9]; ok {
		addrs, err := parseHostAddressesValue(innerValue(m, f.tag))
		if err != nil {
			return nil, err
		}
		result.CAddr = addrs
	}
	if f, ok := m[10]; ok {
		adValue, err := readOneDER(f.content, tagSequence)
		if err != nil {
			return nil, err
		}
		ad, err := parseAuthorizationDataContent(adValue.content)
		if err != nil {
			return nil, err
		}
		result.AuthorizationData = ad
	}
	return result, nil
}

// ParseEncTicketPart parses a decrypted EncTicketPart ([APPLICATION 3]).
func ParseEncTicketPart(der []byte) (*EncTicketPart, error) {
	return parseEncTicketPart(bytes.Clone(der))
}

// ParseAPReq parses a complete AP-REQ ([APPLICATION 14]) and its embedded
// Ticket.  Authenticator decryption is intentionally left to the caller.
func ParseAPReq(der []byte) (*APReq, error) {
	data := bytes.Clone(der)
	inner, raw, err := appSequence(data, ApplicationAPReq)
	if err != nil {
		return nil, err
	}
	fields, err := readContextFields(inner.content, 4)
	if err != nil {
		return nil, err
	}
	m := fieldMap(fields)
	if err := requireFields(m, 0, 1, 2, 3, 4); err != nil {
		return nil, err
	}
	pvno, err := parseInt32(innerValue(m, 0))
	if err != nil {
		return nil, err
	}
	if pvno != 5 {
		return nil, fmt.Errorf("%w: AP-REQ pvno is %d, want 5", ErrInvalidMessage, pvno)
	}
	msgType, err := parseInt32(innerValue(m, 1))
	if err != nil {
		return nil, err
	}
	if msgType != MessageTypeAPReq {
		return nil, fmt.Errorf("%w: AP-REQ msg-type is %d, want 14", ErrInvalidMessage, msgType)
	}
	options, err := parseBitString32(innerValue(m, 2))
	if err != nil {
		return nil, err
	}
	ticket, err := parseTicketApplication(innerValue(m, 3).raw)
	if err != nil {
		return nil, err
	}
	authenticator, err := parseEncryptedDataValue(innerValue(m, 4))
	if err != nil {
		return nil, err
	}
	return &APReq{
		Pvno:          pvno,
		MsgType:       msgType,
		APOptions:     TicketFlags(options),
		Ticket:        ticket,
		Authenticator: authenticator,
		Raw:           raw,
	}, nil
}

func parseLastReqValue(v derValue) ([]LastReqEntry, error) {
	if v.tag != tagSequence {
		return nil, derError("LastReq is not a SEQUENCE")
	}
	var result []LastReqEntry
	body := v.content
	for len(body) > 0 {
		entry, n, err := readDERValue(body)
		if err != nil {
			return nil, err
		}
		if entry.tag != tagSequence {
			return nil, derError("LastReq entry is not a SEQUENCE")
		}
		fields, err := readContextFields(entry.content, 1)
		if err != nil {
			return nil, err
		}
		m := fieldMap(fields)
		if err := requireFields(m, 0, 1); err != nil {
			return nil, err
		}
		lrType, err := parseInt32(innerValue(m, 0))
		if err != nil {
			return nil, err
		}
		lrValue, err := parseKerberosTimeValue(innerValue(m, 1))
		if err != nil {
			return nil, err
		}
		result = append(result, LastReqEntry{LRType: lrType, LRValue: lrValue.Time})
		body = body[n:]
	}
	return result, nil
}

func parseEncKDCRepPartApplication(data []byte) (*EncKDCRepPart, int, error) {
	root, n, err := readDERValue(data)
	if err != nil {
		return nil, 0, err
	}
	if n != len(data) {
		return nil, 0, fmt.Errorf("%w: %d byte(s) after EncKDCRepPart", ErrTrailingData, len(data)-n)
	}
	application := 0
	switch root.tag {
	case byte(0x60 | ApplicationEncASRepPart):
		application = ApplicationEncASRepPart
	case byte(0x60 | ApplicationEncTGSRepPart):
		application = ApplicationEncTGSRepPart
	default:
		return nil, 0, derError("unexpected EncKDCRepPart APPLICATION tag 0x%02x", root.tag)
	}
	inner, err := readOneDER(root.content, tagSequence)
	if err != nil {
		return nil, 0, err
	}
	fields, err := readContextFields(inner.content, 12)
	if err != nil {
		return nil, 0, err
	}
	m := fieldMap(fields)
	if err := requireFields(m, 0, 1, 2, 3, 5, 7, 9, 10); err != nil {
		return nil, 0, err
	}
	flags, err := parseBitString32(innerValue(m, 0))
	if err != nil {
		return nil, 0, err
	}
	key, err := parseKeyValue(innerValue(m, 1))
	if err != nil {
		return nil, 0, err
	}
	lastReq, err := parseLastReqValue(innerValue(m, 2))
	if err != nil {
		return nil, 0, err
	}
	nonce, err := parseUInt32(innerValue(m, 3))
	if err != nil {
		return nil, 0, err
	}
	authTime, err := parseKerberosTimeValue(innerValue(m, 5))
	if err != nil {
		return nil, 0, err
	}
	endTime, err := parseKerberosTimeValue(innerValue(m, 7))
	if err != nil {
		return nil, 0, err
	}
	srealm, err := parseRealmValue(innerValue(m, 9))
	if err != nil {
		return nil, 0, err
	}
	sname, err := parsePrincipalValue(innerValue(m, 10))
	if err != nil {
		return nil, 0, err
	}
	result := &EncKDCRepPart{
		Application: application,
		Flags:       TicketFlags(flags),
		Key:         key,
		LastReq:     lastReq,
		Nonce:       nonce,
		AuthTime:    authTime.Time,
		EndTime:     endTime.Time,
		SRealm:      srealm,
		SName:       sname,
		Raw:         bytes.Clone(data),
	}
	if f, ok := m[4]; ok {
		exp, err := parseKerberosTimeValue(innerValue(m, f.tag))
		if err != nil {
			return nil, 0, err
		}
		result.KeyExpiration = &exp.Time
	}
	if f, ok := m[6]; ok {
		start, err := parseKerberosTimeValue(innerValue(m, f.tag))
		if err != nil {
			return nil, 0, err
		}
		result.StartTime = &start.Time
	}
	if f, ok := m[8]; ok {
		renew, err := parseKerberosTimeValue(innerValue(m, f.tag))
		if err != nil {
			return nil, 0, err
		}
		result.RenewTill = &renew.Time
	}
	if f, ok := m[11]; ok {
		addrs, err := parseHostAddressesValue(innerValue(m, f.tag))
		if err != nil {
			return nil, 0, err
		}
		result.CAddr = addrs
	}
	if f, ok := m[12]; ok {
		padata, err := parsePADataSequence(innerValue(m, f.tag))
		if err != nil {
			return nil, 0, err
		}
		result.EncryptedPAData = padata
	}
	return result, application, nil
}

// ParseEncKDCRepPart parses the decrypted EncASRepPart (APPLICATION 25) or
// EncTGSRepPart (APPLICATION 26) so the caller can validate the response nonce.
func ParseEncKDCRepPart(der []byte) (*EncKDCRepPart, error) {
	result, _, err := parseEncKDCRepPartApplication(bytes.Clone(der))
	return result, err
}
