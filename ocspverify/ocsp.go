package ocspverify

import (
	"crypto/x509"
	"fmt"
	"math/big"
	"time"
)

const tagBoolean = 0x01

// OCSPResponseStatus values from RFC 6960.
type OCSPResponseStatus int

const (
	OCSPStatusSuccessful       OCSPResponseStatus = 0
	OCSPStatusMalformedRequest OCSPResponseStatus = 1
	OCSPStatusInternalError    OCSPResponseStatus = 2
	OCSPStatusTryLater         OCSPResponseStatus = 3
	OCSPStatusSigRequired      OCSPResponseStatus = 5
	OCSPStatusUnauthorized     OCSPResponseStatus = 6
)

// ResponderIDKind distinguishes the two RFC 6960 ResponderID choices.
type ResponderIDKind int

const (
	ResponderByName ResponderIDKind = 1
	ResponderByKey  ResponderIDKind = 2
)

// CertStatusKind is the parsed RFC 6960 CertStatus choice.
type CertStatusKind int

const (
	CertGood    CertStatusKind = 0
	CertRevoked CertStatusKind = 1
	CertUnknown CertStatusKind = 2
)

// AlgorithmIdentifier is the DER AlgorithmIdentifier sequence. Parameters
// contains the complete optional parameter TLV when present.
type AlgorithmIdentifier struct {
	OID        OID
	Parameters []byte
}

// ResponderID preserves both the discriminated form and its original TLV.
type ResponderID struct {
	Kind    ResponderIDKind
	NameDER []byte
	KeyHash []byte
	Raw     []byte
}

// Extension is an X.509/OCSP extension. Value is the content of the outer
// extnValue OCTET STRING, i.e. the DER encoding of the extension value.
type Extension struct {
	OID      OID
	Critical bool
	Value    []byte
	Raw      []byte
}

// CertID binds a SingleResponse to one target certificate and issuer.
type CertID struct {
	Algorithm      AlgorithmIdentifier
	IssuerNameHash []byte
	IssuerKeyHash  []byte
	SerialNumber   *big.Int
}

// CertStatus contains the parsed certificate status.
type CertStatus struct {
	Kind             CertStatusKind
	RevokedAt        time.Time
	RevocationReason int
	HasReason        bool
}

// SingleResponse is one RFC 6960 SingleResponse.
type SingleResponse struct {
	CertID     CertID
	Status     CertStatus
	ThisUpdate time.Time
	NextUpdate *time.Time
	Extensions []Extension
	Raw        []byte
}

// ResponseData is the signed tbsResponseData value.
type ResponseData struct {
	Version     int
	ResponderID ResponderID
	ProducedAt  time.Time
	Responses   []SingleResponse
	Extensions  []Extension
	Raw         []byte
}

// BasicOCSPResponse is the id-pkix-ocsp-basic response payload.
type BasicOCSPResponse struct {
	TBSResponseData    []byte
	TBS                *ResponseData
	SignatureAlgorithm AlgorithmIdentifier
	Signature          []byte
	Certificates       []*x509.Certificate
	CertificateRaw     [][]byte
	Raw                []byte
}

// OCSPResponse is the outer OCSPResponse structure.
type OCSPResponse struct {
	Status       OCSPResponseStatus
	ResponseType OID
	Basic        *BasicOCSPResponse
	Raw          []byte
}

// ParseOCSPResponse strictly parses an outer DER OCSPResponse. A non-success
// status is returned in the struct without parsing responseBytes as basic.
func ParseOCSPResponse(raw []byte) (*OCSPResponse, error) {
	root, err := ParseDER(raw)
	if err != nil {
		return nil, err
	}
	if root.Tag.Class != ClassUniversal || root.Tag.Number != TagSequence || !root.Tag.Constructed {
		return nil, fmt.Errorf("%w: OCSPResponse must be a SEQUENCE", ErrMalformedDER)
	}

	reader := newDERReader(root.Content)
	statusNode, err := reader.readUniversal(TagEnumerated)
	if err != nil {
		return nil, fmt.Errorf("parse responseStatus: %w", err)
	}
	status, err := parseEnumerated(statusNode.Content)
	if err != nil {
		return nil, fmt.Errorf("parse responseStatus: %w", err)
	}

	response := &OCSPResponse{
		Status: OCSPResponseStatus(status),
		Raw:    append([]byte(nil), raw...),
	}
	if reader.remaining() == 0 {
		return response, nil
	}

	responseBytesWrapper, err := reader.readContext(0, true)
	if err != nil {
		return nil, fmt.Errorf("parse responseBytes: %w", err)
	}
	if err := reader.exhaust(); err != nil {
		return nil, fmt.Errorf("parse OCSPResponse: %w", err)
	}

	responseBytesSequence, err := ParseDER(responseBytesWrapper.Content)
	if err != nil {
		return nil, fmt.Errorf("parse ResponseBytes: %w", err)
	}
	if responseBytesSequence.Tag.Class != ClassUniversal || responseBytesSequence.Tag.Number != TagSequence {
		return nil, fmt.Errorf("%w: ResponseBytes must be a SEQUENCE", ErrMalformedDER)
	}

	bytesReader := newDERReader(responseBytesSequence.Content)
	typeNode, err := bytesReader.readUniversal(TagObjectID)
	if err != nil {
		return nil, fmt.Errorf("parse responseType: %w", err)
	}
	responseType, err := parseOID(typeNode.Content)
	if err != nil {
		return nil, fmt.Errorf("parse responseType: %w", err)
	}
	response.ResponseType = responseType

	responsePayloadNode, err := bytesReader.readUniversal(TagOctetString)
	if err != nil {
		return nil, fmt.Errorf("parse response payload: %w", err)
	}
	if err := bytesReader.exhaust(); err != nil {
		return nil, fmt.Errorf("parse ResponseBytes: %w", err)
	}

	if !responseType.Equal(OIDOCSPBasic) {
		return response, nil
	}

	basic, err := ParseBasicOCSPResponse(responsePayloadNode.Content)
	if err != nil {
		return nil, err
	}
	response.Basic = basic
	return response, nil
}

// ParseBasicOCSPResponse strictly parses a DER BasicOCSPResponse.
func ParseBasicOCSPResponse(raw []byte) (*BasicOCSPResponse, error) {
	root, err := ParseDER(raw)
	if err != nil {
		return nil, err
	}
	if root.Tag.Class != ClassUniversal || root.Tag.Number != TagSequence || !root.Tag.Constructed {
		return nil, fmt.Errorf("%w: BasicOCSPResponse must be a SEQUENCE", ErrMalformedDER)
	}

	reader := newDERReader(root.Content)
	tbsNode, err := reader.readConstructedUniversal(TagSequence)
	if err != nil {
		return nil, fmt.Errorf("parse tbsResponseData: %w", err)
	}
	tbs, err := parseResponseData(tbsNode)
	if err != nil {
		return nil, err
	}

	algorithmNode, err := reader.readConstructedUniversal(TagSequence)
	if err != nil {
		return nil, fmt.Errorf("parse signatureAlgorithm: %w", err)
	}
	algorithm, err := parseAlgorithmIdentifier(algorithmNode)
	if err != nil {
		return nil, err
	}

	signatureNode, err := reader.readUniversal(TagBitString)
	if err != nil {
		return nil, fmt.Errorf("parse signature: %w", err)
	}
	signature, err := parseBitString(signatureNode.Content)
	if err != nil {
		return nil, fmt.Errorf("parse signature: %w", err)
	}
	if signature.UnusedBits != 0 {
		return nil, fmt.Errorf("%w: signature BIT STRING has unused bits", ErrMalformedDER)
	}

	basic := &BasicOCSPResponse{
		TBSResponseData:    append([]byte(nil), tbsNode.Raw...),
		TBS:                tbs,
		SignatureAlgorithm: algorithm,
		Signature:          signature.Bytes,
		Raw:                append([]byte(nil), raw...),
	}

	if reader.remaining() > 0 {
		certsWrapper, err := reader.readContext(0, true)
		if err != nil {
			return nil, fmt.Errorf("parse certs: %w", err)
		}
		if err := reader.exhaust(); err != nil {
			return nil, fmt.Errorf("parse BasicOCSPResponse: %w", err)
		}

		certSequence, err := ParseDER(certsWrapper.Content)
		if err != nil {
			return nil, fmt.Errorf("parse certs sequence: %w", err)
		}
		if certSequence.Tag.Class != ClassUniversal || certSequence.Tag.Number != TagSequence {
			return nil, fmt.Errorf("%w: certs must contain a SEQUENCE OF Certificate", ErrMalformedDER)
		}
		certReader := newDERReader(certSequence.Content)
		for certReader.remaining() > 0 {
			certNode, err := certReader.readConstructedUniversal(TagSequence)
			if err != nil {
				return nil, fmt.Errorf("parse embedded certificate: %w", err)
			}
			certificate, err := x509.ParseCertificate(certNode.Raw)
			if err != nil {
				return nil, fmt.Errorf("parse embedded certificate: %w", err)
			}
			basic.Certificates = append(basic.Certificates, certificate)
			basic.CertificateRaw = append(basic.CertificateRaw, append([]byte(nil), certNode.Raw...))
		}
		if err := certReader.exhaust(); err != nil {
			return nil, fmt.Errorf("parse certs: %w", err)
		}
	}

	return basic, nil
}

func parseResponseData(node *DERNode) (*ResponseData, error) {
	if node.Tag.Class != ClassUniversal || node.Tag.Number != TagSequence {
		return nil, fmt.Errorf("%w: ResponseData must be a SEQUENCE", ErrMalformedDER)
	}
	reader := newDERReader(node.Content)
	result := &ResponseData{Raw: append([]byte(nil), node.Raw...)}

	first, err := reader.read()
	if err != nil {
		return nil, fmt.Errorf("parse ResponseData fields: %w", err)
	}
	responderNode := first
	if isContextTag(first, 0, true) {
		versionNode, err := ParseDER(first.Content)
		if err != nil {
			return nil, fmt.Errorf("parse version: %w", err)
		}
		if versionNode.Tag.Class != ClassUniversal || versionNode.Tag.Number != TagInteger {
			return nil, fmt.Errorf("%w: version must be INTEGER", ErrMalformedDER)
		}
		version, err := parseSignedInteger(versionNode.Content)
		if err != nil {
			return nil, fmt.Errorf("parse version: %w", err)
		}
		if version != 0 {
			return nil, fmt.Errorf("%w: unsupported OCSP version %d", ErrMalformedDER, version)
		}
		result.Version = int(version)
		responderNode, err = reader.read()
		if err != nil {
			return nil, fmt.Errorf("parse responderID: %w", err)
		}
	}

	result.ResponderID, err = parseResponderID(responderNode)
	if err != nil {
		return nil, err
	}

	producedAtNode, err := reader.readUniversal(TagGeneralizedTime)
	if err != nil {
		return nil, fmt.Errorf("parse producedAt: %w", err)
	}
	result.ProducedAt, err = parseGeneralizedTime(producedAtNode.Content)
	if err != nil {
		return nil, fmt.Errorf("parse producedAt: %w", err)
	}

	responsesNode, err := reader.readConstructedUniversal(TagSequence)
	if err != nil {
		return nil, fmt.Errorf("parse responses: %w", err)
	}
	result.Responses, err = parseSingleResponses(responsesNode)
	if err != nil {
		return nil, err
	}

	if reader.remaining() > 0 {
		extensionsWrapper, err := reader.readContext(1, true)
		if err != nil {
			return nil, fmt.Errorf("parse responseExtensions: %w", err)
		}
		if err := reader.exhaust(); err != nil {
			return nil, fmt.Errorf("parse ResponseData extensions: %w", err)
		}
		extensionsSequence, err := ParseDER(extensionsWrapper.Content)
		if err != nil {
			return nil, fmt.Errorf("parse responseExtensions sequence: %w", err)
		}
		result.Extensions, err = parseExtensions(extensionsSequence)
		if err != nil {
			return nil, err
		}
	}

	if err := reader.exhaust(); err != nil {
		return nil, fmt.Errorf("parse ResponseData: %w", err)
	}
	return result, nil
}

func parseResponderID(node *DERNode) (ResponderID, error) {
	result := ResponderID{Raw: append([]byte(nil), node.Raw...)}
	if node.Tag.Class != ClassContext {
		return result, fmt.Errorf("%w: ResponderID must be context-tagged", ErrMalformedDER)
	}

	switch node.Tag.Number {
	case int(ResponderByName):
		result.Kind = ResponderByName
		if node.Tag.Constructed {
			nameNode, err := ParseDER(node.Content)
			if err == nil && nameNode.Tag.Class == ClassUniversal && nameNode.Tag.Number == TagSequence {
				result.NameDER = append([]byte(nil), nameNode.Raw...)
				return result, nil
			}
		}
		if !node.Tag.Constructed {
			return result, fmt.Errorf("%w: byName ResponderID must contain a Name", ErrMalformedDER)
		}
		return result, fmt.Errorf("%w: invalid byName ResponderID", ErrMalformedDER)

	case int(ResponderByKey):
		result.Kind = ResponderByKey
		if node.Tag.Constructed {
			hashNode, err := ParseDER(node.Content)
			if err != nil {
				return result, fmt.Errorf("parse byKey KeyHash: %w", err)
			}
			if hashNode.Tag.Class != ClassUniversal || hashNode.Tag.Number != TagOctetString {
				return result, fmt.Errorf("%w: byKey KeyHash must be OCTET STRING", ErrMalformedDER)
			}
			result.KeyHash = append([]byte(nil), hashNode.Content...)
			return result, nil
		}
		result.KeyHash = append([]byte(nil), node.Content...)
		return result, nil

	default:
		return result, fmt.Errorf("%w: unsupported ResponderID tag [%d]", ErrMalformedDER, node.Tag.Number)
	}
}

func parseSingleResponses(node *DERNode) ([]SingleResponse, error) {
	reader := newDERReader(node.Content)
	var responses []SingleResponse
	for reader.remaining() > 0 {
		responseNode, err := reader.readConstructedUniversal(TagSequence)
		if err != nil {
			return nil, fmt.Errorf("parse SingleResponse: %w", err)
		}
		response, err := parseSingleResponse(responseNode)
		if err != nil {
			return nil, err
		}
		responses = append(responses, response)
	}
	if err := reader.exhaust(); err != nil {
		return nil, fmt.Errorf("parse responses: %w", err)
	}
	return responses, nil
}

func parseSingleResponse(node *DERNode) (SingleResponse, error) {
	result := SingleResponse{Raw: append([]byte(nil), node.Raw...)}
	reader := newDERReader(node.Content)

	certIDNode, err := reader.readConstructedUniversal(TagSequence)
	if err != nil {
		return result, fmt.Errorf("parse CertID: %w", err)
	}
	result.CertID, err = parseCertID(certIDNode)
	if err != nil {
		return result, err
	}

	statusNode, err := reader.read()
	if err != nil {
		return result, fmt.Errorf("parse certStatus: %w", err)
	}
	result.Status, err = parseCertStatus(statusNode)
	if err != nil {
		return result, err
	}

	thisUpdateNode, err := reader.readUniversal(TagGeneralizedTime)
	if err != nil {
		return result, fmt.Errorf("parse thisUpdate: %w", err)
	}
	result.ThisUpdate, err = parseGeneralizedTime(thisUpdateNode.Content)
	if err != nil {
		return result, fmt.Errorf("parse thisUpdate: %w", err)
	}

	for reader.remaining() > 0 {
		optionalNode, err := reader.read()
		if err != nil {
			return result, fmt.Errorf("parse optional SingleResponse fields: %w", err)
		}
		if isContextTag(optionalNode, 0, true) {
			nextNode, err := ParseDER(optionalNode.Content)
			if err != nil {
				return result, fmt.Errorf("parse nextUpdate: %w", err)
			}
			if nextNode.Tag.Class != ClassUniversal || nextNode.Tag.Number != TagGeneralizedTime {
				return result, fmt.Errorf("%w: nextUpdate must be GeneralizedTime", ErrMalformedDER)
			}
			nextUpdate, err := parseGeneralizedTime(nextNode.Content)
			if err != nil {
				return result, fmt.Errorf("parse nextUpdate: %w", err)
			}
			result.NextUpdate = &nextUpdate
			continue
		}
		if isContextTag(optionalNode, 1, true) {
			extensionsSequence, err := ParseDER(optionalNode.Content)
			if err != nil {
				return result, fmt.Errorf("parse singleExtensions: %w", err)
			}
			result.Extensions, err = parseExtensions(extensionsSequence)
			if err != nil {
				return result, err
			}
			if err := reader.exhaust(); err != nil {
				return result, fmt.Errorf("parse SingleResponse extensions: %w", err)
			}
			break
		}
		return result, fmt.Errorf("%w: unexpected SingleResponse field tag %d/%d", ErrMalformedDER, optionalNode.Tag.Class, optionalNode.Tag.Number)
	}

	if err := reader.exhaust(); err != nil {
		return result, fmt.Errorf("parse SingleResponse: %w", err)
	}
	return result, nil
}

func parseCertID(node *DERNode) (CertID, error) {
	result := CertID{}
	reader := newDERReader(node.Content)

	algorithmNode, err := reader.readConstructedUniversal(TagSequence)
	if err != nil {
		return result, fmt.Errorf("parse CertID hashAlgorithm: %w", err)
	}
	result.Algorithm, err = parseAlgorithmIdentifier(algorithmNode)
	if err != nil {
		return result, err
	}

	nameHashNode, err := reader.readUniversal(TagOctetString)
	if err != nil {
		return result, fmt.Errorf("parse issuerNameHash: %w", err)
	}
	result.IssuerNameHash = append([]byte(nil), nameHashNode.Content...)

	keyHashNode, err := reader.readUniversal(TagOctetString)
	if err != nil {
		return result, fmt.Errorf("parse issuerKeyHash: %w", err)
	}
	result.IssuerKeyHash = append([]byte(nil), keyHashNode.Content...)

	serialNode, err := reader.readUniversal(TagInteger)
	if err != nil {
		return result, fmt.Errorf("parse serialNumber: %w", err)
	}
	result.SerialNumber, err = parseBigInteger(serialNode.Content)
	if err != nil {
		return result, fmt.Errorf("parse serialNumber: %w", err)
	}

	if err := reader.exhaust(); err != nil {
		return result, fmt.Errorf("parse CertID: %w", err)
	}
	return result, nil
}

func parseCertStatus(node *DERNode) (CertStatus, error) {
	switch {
	case isContextTag(node, 0, false):
		if len(node.Content) != 0 {
			return CertStatus{}, fmt.Errorf("%w: good status must be NULL", ErrMalformedDER)
		}
		return CertStatus{Kind: CertGood}, nil

	case isContextTag(node, 2, false):
		if len(node.Content) != 0 {
			return CertStatus{}, fmt.Errorf("%w: unknown status must be NULL", ErrMalformedDER)
		}
		return CertStatus{Kind: CertUnknown}, nil

	case isContextTag(node, 1, true):
		infoNode, err := ParseDER(node.Content)
		if err != nil {
			return CertStatus{}, fmt.Errorf("parse RevokedInfo: %w", err)
		}
		if infoNode.Tag.Class != ClassUniversal || infoNode.Tag.Number != TagSequence {
			return CertStatus{}, fmt.Errorf("%w: RevokedInfo must be SEQUENCE", ErrMalformedDER)
		}
		reader := newDERReader(infoNode.Content)
		revokedAtNode, err := reader.readUniversal(TagGeneralizedTime)
		if err != nil {
			return CertStatus{}, fmt.Errorf("parse revocationTime: %w", err)
		}
		revokedAt, err := parseGeneralizedTime(revokedAtNode.Content)
		if err != nil {
			return CertStatus{}, fmt.Errorf("parse revocationTime: %w", err)
		}
		status := CertStatus{Kind: CertRevoked, RevokedAt: revokedAt}
		if reader.remaining() > 0 {
			reasonWrapper, err := reader.readContext(0, true)
			if err != nil {
				return CertStatus{}, fmt.Errorf("parse revocationReason: %w", err)
			}
			if err := reader.exhaust(); err != nil {
				return CertStatus{}, fmt.Errorf("parse RevokedInfo: %w", err)
			}
			reasonNode, err := ParseDER(reasonWrapper.Content)
			if err != nil {
				return CertStatus{}, fmt.Errorf("parse revocationReason: %w", err)
			}
			if reasonNode.Tag.Class != ClassUniversal || reasonNode.Tag.Number != TagEnumerated {
				return CertStatus{}, fmt.Errorf("%w: revocationReason must be ENUMERATED", ErrMalformedDER)
			}
			reason, err := parseEnumerated(reasonNode.Content)
			if err != nil {
				return CertStatus{}, fmt.Errorf("parse revocationReason: %w", err)
			}
			status.RevocationReason = reason
			status.HasReason = true
		}
		return status, nil

	default:
		return CertStatus{}, fmt.Errorf("%w: unsupported CertStatus tag class=%d number=%d constructed=%v",
			ErrMalformedDER, node.Tag.Class, node.Tag.Number, node.Tag.Constructed)
	}
}

func parseAlgorithmIdentifier(node *DERNode) (AlgorithmIdentifier, error) {
	if node.Tag.Class != ClassUniversal || node.Tag.Number != TagSequence || !node.Tag.Constructed {
		return AlgorithmIdentifier{}, fmt.Errorf("%w: AlgorithmIdentifier must be SEQUENCE", ErrMalformedDER)
	}
	reader := newDERReader(node.Content)
	oidNode, err := reader.readUniversal(TagObjectID)
	if err != nil {
		return AlgorithmIdentifier{}, fmt.Errorf("algorithm OID: %w", err)
	}
	oid, err := parseOID(oidNode.Content)
	if err != nil {
		return AlgorithmIdentifier{}, err
	}
	result := AlgorithmIdentifier{OID: oid}
	if reader.remaining() > 0 {
		parameters, err := reader.read()
		if err != nil {
			return AlgorithmIdentifier{}, fmt.Errorf("algorithm parameters: %w", err)
		}
		result.Parameters = append([]byte(nil), parameters.Raw...)
	}
	if err := reader.exhaust(); err != nil {
		return AlgorithmIdentifier{}, fmt.Errorf("AlgorithmIdentifier: %w", err)
	}
	return result, nil
}

func parseExtensions(node *DERNode) ([]Extension, error) {
	if node.Tag.Class != ClassUniversal || node.Tag.Number != TagSequence {
		return nil, fmt.Errorf("%w: Extensions must be SEQUENCE", ErrMalformedDER)
	}
	reader := newDERReader(node.Content)
	var extensions []Extension
	for reader.remaining() > 0 {
		extensionNode, err := reader.readConstructedUniversal(TagSequence)
		if err != nil {
			return nil, fmt.Errorf("parse Extension: %w", err)
		}
		extensionReader := newDERReader(extensionNode.Content)
		oidNode, err := extensionReader.readUniversal(TagObjectID)
		if err != nil {
			return nil, fmt.Errorf("parse extension OID: %w", err)
		}
		oid, err := parseOID(oidNode.Content)
		if err != nil {
			return nil, err
		}
		extension := Extension{OID: oid, Raw: append([]byte(nil), extensionNode.Raw...)}

		next, err := extensionReader.read()
		if err != nil {
			return nil, fmt.Errorf("parse extension fields: %w", err)
		}
		valueNode := next
		if next.Tag.Class == ClassUniversal && next.Tag.Number == tagBoolean {
			extension.Critical, err = parseBoolean(next.Content)
			if err != nil {
				return nil, err
			}
			valueNode, err = extensionReader.readUniversal(TagOctetString)
			if err != nil {
				return nil, fmt.Errorf("parse extnValue: %w", err)
			}
		} else if next.Tag.Class != ClassUniversal || next.Tag.Number != TagOctetString {
			return nil, fmt.Errorf("%w: Extension expected BOOLEAN or OCTET STRING", ErrMalformedDER)
		}
		extension.Value = append([]byte(nil), valueNode.Content...)
		if err := extensionReader.exhaust(); err != nil {
			return nil, fmt.Errorf("parse Extension: %w", err)
		}
		extensions = append(extensions, extension)
	}
	if err := reader.exhaust(); err != nil {
		return nil, fmt.Errorf("parse Extensions: %w", err)
	}
	return extensions, nil
}

func parseBigInteger(content []byte) (*big.Int, error) {
	if len(content) == 0 {
		return nil, fmt.Errorf("empty INTEGER")
	}
	if len(content) > 1 {
		if content[0] == 0x00 && content[1]&0x80 == 0 {
			return nil, fmt.Errorf("non-minimal positive INTEGER")
		}
		if content[0] == 0xff && content[1]&0x80 != 0 {
			return nil, fmt.Errorf("non-minimal negative INTEGER")
		}
	}
	if content[0]&0x80 == 0 {
		return new(big.Int).SetBytes(content), nil
	}
	positive := new(big.Int).SetBytes(content)
	modulus := new(big.Int).Lsh(big.NewInt(1), uint(len(content)*8))
	return new(big.Int).Sub(positive, modulus), nil
}

func findExtension(extensions []Extension, oid OID) *Extension {
	for i := range extensions {
		if extensions[i].OID.Equal(oid) {
			return &extensions[i]
		}
	}
	return nil
}

func extensionOCTETValue(extension *Extension) ([]byte, error) {
	node, err := ParseDER(extension.Value)
	if err != nil {
		return nil, fmt.Errorf("parse extension value %s: %w", extension.OID.String(), err)
	}
	if node.Tag.Class != ClassUniversal || node.Tag.Number != TagOctetString {
		return nil, fmt.Errorf("%w: extension %s value is not OCTET STRING", ErrMalformedDER, extension.OID.String())
	}
	return append([]byte(nil), node.Content...), nil
}
