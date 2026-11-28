package mailauth

import (
	"bytes"
	"crypto"
	"crypto/ed25519"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/base64"
	"fmt"
	"strconv"
	"strings"
	"time"
)

const (
	AlgorithmRSASHA256     = "rsa-sha256"
	AlgorithmEd25519SHA256 = "ed25519-sha256"
	AlgorithmRSASHA1       = "rsa-sha1"
)

// DKIMStatus is the policy-level result of a signature verification. Pass is
// only reported for a cryptographically valid signature that is also free of
// truncation and header-oversigning attacks.
type DKIMStatus string

const (
	DKIMStatusPass DKIMStatus = "pass"
	DKIMStatusFail DKIMStatus = "fail"
	DKIMStatusNone DKIMStatus = "none"
)

// DKIMSignature is the parsed tag set of one DKIM-Signature field.
type DKIMSignature struct {
	FieldIndex             int               `json:"field_index"`
	Version                string            `json:"version"`
	Algorithm              string            `json:"algorithm"`
	HeaderCanonicalization Canonicalization  `json:"header_canonicalization"`
	BodyCanonicalization   Canonicalization  `json:"body_canonicalization"`
	Domain                 string            `json:"domain"`
	Selector               string            `json:"selector"`
	SignedHeaders          []string          `json:"signed_headers"`
	BodyHash               []byte            `json:"body_hash"`
	Signature              []byte            `json:"signature"`
	Timestamp              *int64            `json:"timestamp,omitempty"`
	Expiration             *int64            `json:"expiration,omitempty"`
	BodyLength             *int              `json:"body_length,omitempty"`
	Tags                   map[string]string `json:"tags"`
	TagOrder               []string          `json:"tag_order"`
}

// DKIMError carries a stable diagnostic code for malformed signatures.
type DKIMError struct {
	Code    string
	Message string
}

func (e *DKIMError) Error() string {
	return fmt.Sprintf("%s: %s", e.Code, e.Message)
}

// DKIMResult describes one signature verification attempt. SignatureValid
// means the b= signature itself verified; Pass additionally requires a valid
// body hash, acceptable algorithm, non-expired timestamp, and no attack flags.
type DKIMResult struct {
	SignatureIndex      int            `json:"signature_index"`
	Signature           *DKIMSignature `json:"signature,omitempty"`
	Domain              string         `json:"domain,omitempty"`
	Selector            string         `json:"selector,omitempty"`
	Status              DKIMStatus     `json:"status"`
	Pass                bool           `json:"pass"`
	Trusted             bool           `json:"trusted"`
	BodyHashValid       bool           `json:"body_hash_valid"`
	SignatureValid      bool           `json:"signature_valid"`
	ComputedBodyHash    []byte         `json:"computed_body_hash,omitempty"`
	SignatureInputHash  []byte         `json:"signature_input_hash,omitempty"`
	CanonicalBodyLength int            `json:"canonical_body_length"`
	SelectedHeaders     []int          `json:"selected_headers,omitempty"`
	AttackCodes         []string       `json:"attack_codes,omitempty"`
	Findings            []Finding      `json:"findings,omitempty"`
}

// HasAttack reports whether an attack code was raised.
func (r *DKIMResult) HasAttack(code string) bool {
	if r == nil {
		return false
	}
	for _, c := range r.AttackCodes {
		if c == code {
			return true
		}
	}
	return false
}

// ParseDKIMSignature parses and validates the mandatory tag structure of a
// DKIM-Signature field. Unknown extension tags are retained but ignored.
func ParseDKIMSignature(field *HeaderField) (*DKIMSignature, error) {
	if field == nil {
		return nil, &DKIMError{Code: CodeDKIMParseError, Message: "nil header field"}
	}
	if !strings.EqualFold(field.Name, "dkim-signature") {
		return nil, &DKIMError{
			Code:    CodeDKIMParseError,
			Message: "header is not DKIM-Signature",
		}
	}

	tags, order, err := parseTagList(field.Value)
	if err != nil {
		return nil, err
	}
	for _, required := range []string{"v", "a", "d", "s", "h", "bh", "b"} {
		if _, ok := tags[required]; !ok {
			return nil, &DKIMError{
				Code:    CodeDKIMMissingRequiredTag,
				Message: fmt.Sprintf("mandatory tag %s= is missing", required),
			}
		}
	}
	if len(order) == 0 || order[0] != "v" {
		return nil, &DKIMError{
			Code:    CodeDKIMUnsupportedVersion,
			Message: "v= must be the first tag",
		}
	}
	if strings.TrimSpace(tags["v"]) != "1" {
		return nil, &DKIMError{
			Code:    CodeDKIMUnsupportedVersion,
			Message: "only v=1 is supported",
		}
	}

	sig := &DKIMSignature{
		FieldIndex: field.Index,
		Version:    "1",
		Algorithm:  strings.ToLower(strings.TrimSpace(tags["a"])),
		Domain:     strings.ToLower(strings.TrimSpace(tags["d"])),
		Selector:   strings.TrimSpace(tags["s"]),
		Tags:       tags,
		TagOrder:   order,
	}
	if sig.Algorithm == "" || sig.Domain == "" || sig.Selector == "" {
		return nil, &DKIMError{
			Code:    CodeDKIMParseError,
			Message: "a=, d=, and s= must be non-empty",
		}
	}
	if !validDomainName(sig.Domain) {
		return nil, &DKIMError{
			Code:    CodeDKIMParseError,
			Message: fmt.Sprintf("invalid signing domain %q", sig.Domain),
		}
	}
	if !validSelector(sig.Selector) {
		return nil, &DKIMError{
			Code:    CodeDKIMParseError,
			Message: fmt.Sprintf("invalid selector %q", sig.Selector),
		}
	}

	sig.HeaderCanonicalization, sig.BodyCanonicalization = CanonicalizationSimple, CanonicalizationSimple
	if rawCanon, ok := tags["c"]; ok {
		parts := strings.Split(strings.ToLower(removeFWS(rawCanon)), "/")
		if len(parts) < 1 || len(parts) > 2 {
			return nil, &DKIMError{
				Code:    CodeDKIMUnsupportedCanon,
				Message: "c= must contain one or two canonicalization names",
			}
		}
		headerCanon, canonErr := ParseCanonicalization(parts[0])
		if canonErr != nil {
			return nil, &DKIMError{Code: CodeDKIMUnsupportedCanon, Message: canonErr.Error()}
		}
		bodyCanon := CanonicalizationSimple
		if len(parts) == 2 {
			bodyCanon, canonErr = ParseCanonicalization(parts[1])
			if canonErr != nil {
				return nil, &DKIMError{Code: CodeDKIMUnsupportedCanon, Message: canonErr.Error()}
			}
		}
		sig.HeaderCanonicalization = headerCanon
		sig.BodyCanonicalization = bodyCanon
	}

	rawHeaders := tags["h"]
	if rawHeaders == "" {
		return nil, &DKIMError{
			Code:    CodeDKIMFromNotSigned,
			Message: "h= does not include From",
		}
	}
	for _, rawName := range strings.Split(rawHeaders, ":") {
		name := strings.ToLower(strings.TrimSpace(rawName))
		if name == "" || !validHeaderName(name) {
			return nil, &DKIMError{
				Code:    CodeDKIMParseError,
				Message: fmt.Sprintf("invalid h= entry %q", rawName),
			}
		}
		sig.SignedHeaders = append(sig.SignedHeaders, name)
	}
	hasFrom := false
	for _, name := range sig.SignedHeaders {
		if name == "from" {
			hasFrom = true
			break
		}
	}
	if !hasFrom {
		return nil, &DKIMError{
			Code:    CodeDKIMFromNotSigned,
			Message: "h= does not include From",
		}
	}

	sig.BodyHash, err = decodeBase64Tag(tags["bh"])
	if err != nil {
		return nil, &DKIMError{
			Code:    CodeDKIMBodyHashInvalid,
			Message: "bh= is not valid base64",
		}
	}
	if len(sig.BodyHash) != sha256.Size {
		return nil, &DKIMError{
			Code:    CodeDKIMBodyHashInvalid,
			Message: "bh= must decode to a 32-byte SHA-256 digest",
		}
	}
	sig.Signature, err = decodeBase64Tag(tags["b"])
	if err != nil || len(sig.Signature) == 0 {
		return nil, &DKIMError{
			Code:    CodeDKIMSignatureInvalid,
			Message: "b= is missing a valid signature",
		}
	}

	if t, ok := tags["t"]; ok {
		value, parseErr := parseUnsignedDecimal("t", t)
		if parseErr != nil {
			return nil, parseErr
		}
		sig.Timestamp = &value
	}
	if x, ok := tags["x"]; ok {
		value, parseErr := parseUnsignedDecimal("x", x)
		if parseErr != nil {
			return nil, parseErr
		}
		if sig.Timestamp != nil && value < *sig.Timestamp {
			return nil, &DKIMError{
				Code:    CodeDKIMInvalidTimestamp,
				Message: "x= expiration precedes t= timestamp",
			}
		}
		sig.Expiration = &value
	}
	if l, ok := tags["l"]; ok {
		value64, parseErr := parseNonNegativeDecimal(l)
		if parseErr != nil {
			return nil, &DKIMError{
				Code:    CodeDKIMInvalidBodyLength,
				Message: "l= must be a non-negative decimal integer",
			}
		}
		value := int(value64)
		if int64(value) != value64 {
			return nil, &DKIMError{
				Code:    CodeDKIMInvalidBodyLength,
				Message: "l= is out of range",
			}
		}
		sig.BodyLength = &value
	}
	return sig, nil
}

func parseTagList(value string) (map[string]string, []string, error) {
	tags := make(map[string]string)
	order := make([]string, 0, 12)
	segments := strings.Split(value, ";")
	for i, rawSegment := range segments {
		segment := strings.TrimSpace(rawSegment)
		if segment == "" {
			if i == len(segments)-1 {
				continue
			}
			return nil, nil, &DKIMError{
				Code:    CodeDKIMParseError,
				Message: "empty tag segment",
			}
		}
		eq := strings.IndexByte(segment, '=')
		if eq <= 0 {
			return nil, nil, &DKIMError{
				Code:    CodeDKIMParseError,
				Message: "tag segment has no name=value form",
			}
		}
		name := strings.ToLower(strings.TrimSpace(segment[:eq]))
		if !validTagName(name) {
			return nil, nil, &DKIMError{
				Code:    CodeDKIMParseError,
				Message: fmt.Sprintf("invalid tag name %q", name),
			}
		}
		if _, exists := tags[name]; exists {
			return nil, nil, &DKIMError{
				Code:    CodeDKIMDuplicateTag,
				Message: fmt.Sprintf("duplicate tag %s=", name),
			}
		}
		tags[name] = strings.TrimSpace(segment[eq+1:])
		order = append(order, name)
	}
	return tags, order, nil
}

func validTagName(name string) bool {
	if name == "" {
		return false
	}
	for i := 0; i < len(name); i++ {
		c := name[i]
		if (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') {
			continue
		}
		if i > 0 && ((c >= '0' && c <= '9') || c == '_') {
			continue
		}
		return false
	}
	return true
}

func validSelector(selector string) bool {
	if selector == "" || len(selector) > 255 {
		return false
	}
	for i := 0; i < len(selector); i++ {
		c := selector[i]
		if c < 33 || c > 126 || c == ';' || c == ':' {
			return false
		}
	}
	return true
}

func decodeBase64Tag(value string) ([]byte, error) {
	compact := removeFWS(value)
	decoded, err := base64.StdEncoding.DecodeString(compact)
	if err == nil {
		return decoded, nil
	}
	// Older signers occasionally omit the final padding character. Accept the
	// unpadded form as well, while still rejecting non-base64 characters.
	return base64.RawStdEncoding.DecodeString(compact)
}

func removeFWS(value string) string {
	return strings.Map(func(r rune) rune {
		switch r {
		case ' ', '\t', '\r', '\n':
			return -1
		}
		return r
	}, value)
}

func parseUnsignedDecimal(name, value string) (int64, *DKIMError) {
	parsed, err := parseNonNegativeDecimal(value)
	if err != nil {
		return 0, &DKIMError{
			Code:    CodeDKIMInvalidTimestamp,
			Message: name + "= must be a non-negative decimal integer",
		}
	}
	return parsed, nil
}

func parseNonNegativeDecimal(value string) (int64, error) {
	value = strings.TrimSpace(value)
	if value == "" || !allDigits(value) {
		return 0, fmt.Errorf("not a decimal integer")
	}
	parsed, err := strconv.ParseInt(value, 10, 64)
	if err != nil {
		return 0, err
	}
	return parsed, nil
}

func allDigits(value string) bool {
	for i := 0; i < len(value); i++ {
		if value[i] < '0' || value[i] > '9' {
			return false
		}
	}
	return true
}

// DKIMKeyResolver supplies the public key for a signing domain and selector.
type DKIMKeyResolver func(domain, selector string) (crypto.PublicKey, error)

// MapKeyResolver returns a resolver backed by a map keyed by
// "domain/selector" (domain lowercased).
func MapKeyResolver(keys map[string]crypto.PublicKey) DKIMKeyResolver {
	return func(domain, selector string) (crypto.PublicKey, error) {
		key, ok := keys[strings.ToLower(domain)+"/"+selector]
		if !ok {
			return nil, fmt.Errorf("no key for %s/%s", domain, selector)
		}
		return key, nil
	}
}

// VerifyDKIM verifies a single DKIM-Signature by index. The optional now value
// controls expiration checks and makes tests deterministic.
func VerifyDKIM(message *Message, signatureIndex int, key crypto.PublicKey, now ...time.Time) *DKIMResult {
	at := time.Now()
	if len(now) > 0 {
		at = now[0]
	}
	result := &DKIMResult{
		SignatureIndex: signatureIndex,
		Status:         DKIMStatusFail,
	}
	if message == nil {
		result.Findings = append(result.Findings, finding(
			CodeMalformedMessage, SeverityCritical, -1, "", "message is nil",
		))
		return result
	}
	if signatureIndex < 0 || signatureIndex >= len(message.Headers) {
		result.Findings = append(result.Findings, finding(
			CodeDKIMSignatureFieldMissing, SeverityCritical, signatureIndex, "DKIM-Signature",
			"signature index is outside the message header list",
		))
		return result
	}
	field := &message.Headers[signatureIndex]
	sig, err := ParseDKIMSignature(field)
	if err != nil {
		result.addDKIMError(err)
		return result
	}
	result.Signature = sig
	result.Domain = sig.Domain
	result.Selector = sig.Selector
	return verifyParsedDKIM(message, field, sig, key, at, result)
}

// VerifyDKIMSignature is a convenience wrapper when the caller already has the
// HeaderField. The field must belong to message.
func VerifyDKIMSignature(message *Message, field *HeaderField, key crypto.PublicKey, now ...time.Time) *DKIMResult {
	if field == nil {
		result := &DKIMResult{SignatureIndex: -1, Status: DKIMStatusFail}
		result.Findings = append(result.Findings, finding(
			CodeDKIMSignatureFieldMissing, SeverityCritical, -1, "DKIM-Signature",
			"DKIM-Signature field is nil",
		))
		return result
	}
	return VerifyDKIM(message, field.Index, key, now...)
}

// VerifyAllDKIM parses and verifies every DKIM-Signature field in message.
func VerifyAllDKIM(message *Message, resolver DKIMKeyResolver, now time.Time) []*DKIMResult {
	if message == nil {
		return []*DKIMResult{{
			SignatureIndex: -1,
			Status:         DKIMStatusFail,
			Findings: []Finding{finding(
				CodeMalformedMessage, SeverityCritical, -1, "", "message is nil",
			)},
		}}
	}
	fields := message.HeadersNamed("dkim-signature")
	results := make([]*DKIMResult, 0, len(fields))
	for _, field := range fields {
		result := &DKIMResult{SignatureIndex: field.Index, Status: DKIMStatusFail}
		sig, err := ParseDKIMSignature(field)
		if err != nil {
			result.addDKIMError(err)
			results = append(results, result)
			continue
		}
		result.Signature = sig
		result.Domain = sig.Domain
		result.Selector = sig.Selector
		if resolver == nil {
			result.Findings = append(result.Findings, finding(
				CodeDKIMKeyUnavailable, SeverityCritical, field.Index, "DKIM-Signature",
				"no public-key resolver was supplied",
			))
			results = append(results, result)
			continue
		}
		key, keyErr := resolver(sig.Domain, sig.Selector)
		if keyErr != nil || key == nil {
			message := "public key could not be resolved"
			if keyErr != nil {
				message += ": " + keyErr.Error()
			}
			result.Findings = append(result.Findings, finding(
				CodeDKIMKeyUnavailable, SeverityCritical, field.Index, "DKIM-Signature", message,
			))
			results = append(results, result)
			continue
		}
		results = append(results, verifyParsedDKIM(message, field, sig, key, now, result))
	}
	return results
}

func verifyParsedDKIM(
	message *Message,
	field *HeaderField,
	sig *DKIMSignature,
	key crypto.PublicKey,
	now time.Time,
	result *DKIMResult,
) *DKIMResult {
	canonicalBody, err := CanonicalizeBody(message.Body, sig.BodyCanonicalization)
	if err != nil {
		result.Findings = append(result.Findings, finding(
			CodeDKIMUnsupportedCanon, SeverityCritical, field.Index, "DKIM-Signature", err.Error(),
		))
		return result
	}
	result.CanonicalBodyLength = len(canonicalBody)

	bodyForHash := canonicalBody
	if sig.BodyLength != nil {
		l := *sig.BodyLength
		if l > len(canonicalBody) {
			result.Findings = append(result.Findings, finding(
				CodeDKIMInvalidBodyLength, SeverityCritical, field.Index, "DKIM-Signature",
				"l= exceeds the canonicalized body length",
			))
			bodyForHash = canonicalBody
		} else {
			bodyForHash = canonicalBody[:l]
			if l < len(canonicalBody) {
				result.addAttack(
					CodeBodyLengthTruncationAttack,
					finding(
						CodeBodyLengthTruncationAttack, SeverityCritical, field.Index, "DKIM-Signature",
						"l= signs only a prefix of the canonicalized body; appended content is attacker-controlled",
					),
				)
			}
		}
	}
	computedBodyHash := sha256.Sum256(bodyForHash)
	result.ComputedBodyHash = append([]byte(nil), computedBodyHash[:]...)
	if subtle.ConstantTimeCompare(computedBodyHash[:], sig.BodyHash) == 1 {
		result.BodyHashValid = true
	} else {
		result.Findings = append(result.Findings, finding(
			CodeDKIMBodyHashMismatch, SeverityCritical, field.Index, "DKIM-Signature",
			"computed SHA-256 body hash does not match bh=",
		))
	}

	headerData, selected, headerErr := buildDKIMSignatureInput(message, field, sig)
	if headerErr != nil {
		result.addDKIMError(headerErr)
		return result
	}
	result.SelectedHeaders = selected
	headerDigest := sha256.Sum256(headerData)
	result.SignatureInputHash = append([]byte(nil), headerDigest[:]...)

	algorithmAccepted := true
	switch sig.Algorithm {
	case AlgorithmRSASHA256:
		publicKey, ok := asRSAPublicKey(key)
		if !ok || publicKey == nil {
			algorithmAccepted = false
			result.Findings = append(result.Findings, finding(
				CodeDKIMKeyUnavailable, SeverityCritical, field.Index, "DKIM-Signature",
				"rsa-sha256 requires an *rsa.PublicKey",
			))
			break
		}
		if verifyErr := rsa.VerifyPKCS1v15(publicKey, crypto.SHA256, headerDigest[:], sig.Signature); verifyErr != nil {
			result.Findings = append(result.Findings, finding(
				CodeDKIMSignatureInvalid, SeverityCritical, field.Index, "DKIM-Signature",
				"RSA signature verification failed: "+verifyErr.Error(),
			))
		} else {
			result.SignatureValid = true
		}
	case AlgorithmEd25519SHA256:
		publicKey, ok := asEd25519PublicKey(key)
		if !ok || len(publicKey) != ed25519.PublicKeySize {
			algorithmAccepted = false
			result.Findings = append(result.Findings, finding(
				CodeDKIMKeyUnavailable, SeverityCritical, field.Index, "DKIM-Signature",
				"ed25519-sha256 requires an ed25519.PublicKey",
			))
			break
		}
		if !ed25519.Verify(publicKey, headerDigest[:], sig.Signature) {
			result.Findings = append(result.Findings, finding(
				CodeDKIMSignatureInvalid, SeverityCritical, field.Index, "DKIM-Signature",
				"Ed25519 signature verification failed",
			))
		} else {
			result.SignatureValid = true
		}
	case AlgorithmRSASHA1:
		algorithmAccepted = false
		result.Findings = append(result.Findings, finding(
			CodeDKIMWeakAlgorithm, SeverityCritical, field.Index, "DKIM-Signature",
			"rsa-sha1 is a weak/deprecated DKIM algorithm and cannot authenticate mail",
		))
		result.addAttackCode(CodeDKIMWeakAlgorithm)
	default:
		algorithmAccepted = false
		if strings.Contains(sig.Algorithm, "sha1") {
			result.Findings = append(result.Findings, finding(
				CodeDKIMWeakAlgorithm, SeverityCritical, field.Index, "DKIM-Signature",
				"SHA-1 based DKIM algorithms are rejected",
			))
			result.addAttackCode(CodeDKIMWeakAlgorithm)
		} else {
			result.Findings = append(result.Findings, finding(
				CodeDKIMUnsupportedAlgorithm, SeverityCritical, field.Index, "DKIM-Signature",
				"unsupported DKIM algorithm "+sig.Algorithm,
			))
		}
	}

	expired := false
	if sig.Expiration != nil && *sig.Expiration < now.Unix() {
		expired = true
		result.Findings = append(result.Findings, finding(
			CodeDKIMExpired, SeverityCritical, field.Index, "DKIM-Signature",
			"signature expiration x= is in the past",
		))
	}

	if oversignFindings, oversignAttacks := detectOversigning(message, sig); len(oversignFindings) > 0 {
		result.Findings = append(result.Findings, oversignFindings...)
		for _, code := range oversignAttacks {
			result.addAttackCode(code)
		}
	}

	if result.BodyHashValid &&
		result.SignatureValid &&
		algorithmAccepted &&
		!expired &&
		len(result.AttackCodes) == 0 {
		result.Status = DKIMStatusPass
		result.Pass = true
		result.Trusted = true
	} else {
		result.Status = DKIMStatusFail
		result.Pass = false
		result.Trusted = false
	}
	return result
}

func asRSAPublicKey(key crypto.PublicKey) (*rsa.PublicKey, bool) {
	switch typed := key.(type) {
	case *rsa.PublicKey:
		return typed, typed != nil
	case rsa.PublicKey:
		return &typed, true
	default:
		return nil, false
	}
}

func asEd25519PublicKey(key crypto.PublicKey) (ed25519.PublicKey, bool) {
	switch typed := key.(type) {
	case ed25519.PublicKey:
		return typed, len(typed) == ed25519.PublicKeySize
	case *ed25519.PublicKey:
		if typed == nil {
			return nil, false
		}
		return *typed, len(*typed) == ed25519.PublicKeySize
	default:
		return nil, false
	}
}

func (r *DKIMResult) addDKIMError(err error) {
	code := CodeDKIMParseError
	message := err.Error()
	if typed, ok := err.(*DKIMError); ok {
		code = typed.Code
		message = typed.Message
	}
	r.Findings = append(r.Findings, finding(code, SeverityCritical, r.SignatureIndex, "DKIM-Signature", message))
}

func (r *DKIMResult) addAttack(code string, f Finding) {
	r.addAttackCode(code)
	r.Findings = append(r.Findings, f)
}

func (r *DKIMResult) addAttackCode(code string) {
	for _, existing := range r.AttackCodes {
		if existing == code {
			return
		}
	}
	r.AttackCodes = append(r.AttackCodes, code)
}

func buildDKIMSignatureInput(
	message *Message,
	field *HeaderField,
	sig *DKIMSignature,
) ([]byte, []int, error) {
	used := make([]bool, len(message.Headers))
	selected := make([]int, 0, len(sig.SignedHeaders))
	var data bytes.Buffer

	for i := len(sig.SignedHeaders) - 1; i >= 0; i-- {
		name := sig.SignedHeaders[i]
		found := -1
		for j := len(message.Headers) - 1; j >= 0; j-- {
			if j == field.Index || used[j] {
				continue
			}
			if message.Headers[j].Name == name {
				found = j
				break
			}
		}
		if found < 0 {
			// RFC 6376 section 3.5: a header name listed in h= but absent from
			// the message contributes nothing (the null input). This is also
			// the mechanism that makes intentional oversigning work.
			continue
		}
		used[found] = true
		selected = append(selected, found)
		canonical, canonErr := CanonicalizeHeader(&message.Headers[found], sig.HeaderCanonicalization)
		if canonErr != nil {
			return nil, selected, &DKIMError{
				Code:    CodeDKIMParseError,
				Message: canonErr.Error(),
			}
		}
		data.Write(canonical)
	}

	canonicalSignature, canonErr := canonicalizeSignatureHeader(field, sig.HeaderCanonicalization)
	if canonErr != nil {
		return nil, selected, &DKIMError{
			Code:    CodeDKIMParseError,
			Message: canonErr.Error(),
		}
	}
	data.Write(canonicalSignature)
	return data.Bytes(), selected, nil
}

func detectOversigning(
	message *Message,
	sig *DKIMSignature,
) ([]Finding, []string) {
	signedCounts := make(map[string]int, len(sig.SignedHeaders))
	for _, name := range sig.SignedHeaders {
		signedCounts[name]++
	}
	var findings []Finding
	var attacks []string
	for _, name := range []string{
		"from", "subject", "sender", "reply-to", "to", "cc", "date", "message-id",
		"in-reply-to", "references",
	} {
		fields := message.HeadersNamed(name)
		if len(fields) < 2 || signedCounts[name] >= len(fields) {
			continue
		}
		code := CodeHeaderOversigningAttack
		switch name {
		case "from":
			code = CodeUnsignedDuplicateFrom
		case "subject":
			code = CodeUnsignedDuplicateSubject
		case "sender":
			code = CodeUnsignedDuplicateSender
		case "reply-to":
			code = CodeUnsignedDuplicateReplyTo
		}
		findings = append(findings, finding(
			code, SeverityCritical, fields[0].Index, fields[0].RawName,
			fmt.Sprintf("%s appears %d time(s) but h= covers only %d; at least one unsigned copy can override the displayed value",
				name, len(fields), signedCounts[name]),
		))
		attacks = append(attacks, CodeHeaderOversigningAttack, code)
	}
	return findings, attacks
}
