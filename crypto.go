package prins

import (
	"bytes"
	"crypto/aes"
	"crypto/cipher"
	"crypto/ecdsa"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"math/big"
	"strconv"
)

const (
	jweAlgorithmDirect = "dir"
	jweIVLength        = 12
	jweTagLength       = 16
	es256SignatureSize = 64
)

var strictBase64URL = base64.RawURLEncoding.Strict()

func decodeBase64URL(field, encoded string) ([]byte, error) {
	if encoded == "" {
		return nil, fmt.Errorf("%s is empty", field)
	}
	decoded, err := strictBase64URL.DecodeString(encoded)
	if err != nil {
		return nil, fmt.Errorf("%s is not unpadded base64url: %w", field, err)
	}
	return decoded, nil
}

func contentKeySize(contentEncryption string) (int, error) {
	switch contentEncryption {
	case "A128GCM":
		return 16, nil
	case "A192GCM":
		return 24, nil
	case "A256GCM":
		return 32, nil
	default:
		return 0, fmt.Errorf("unsupported content encryption %q", contentEncryption)
	}
}

func sealJWE(sessionKey []byte, policy ProtectionPolicy, securityContextID string, aad, plaintext []byte) (*FlatJWE, error) {
	expectedKeySize, err := contentKeySize(policy.ContentEncryption)
	if err != nil {
		return nil, err
	}
	if len(sessionKey) != expectedKeySize {
		return nil, fmt.Errorf("session key length %d does not match %s", len(sessionKey), policy.ContentEncryption)
	}
	header, err := json.Marshal(map[string]string{
		"alg":               policy.KeyManagement,
		"enc":               policy.ContentEncryption,
		"securityContextId": securityContextID,
	})
	if err != nil {
		return nil, err
	}
	protected := strictBase64URL.EncodeToString(header)
	aadEncoded := strictBase64URL.EncodeToString(aad)
	additionalData := []byte(protected + "." + aadEncoded)

	block, err := aes.NewCipher(sessionKey)
	if err != nil {
		return nil, err
	}
	gcm, err := cipher.NewGCM(block)
	if err != nil {
		return nil, err
	}
	iv := make([]byte, jweIVLength)
	if _, err := rand.Read(iv); err != nil {
		return nil, err
	}
	sealed := gcm.Seal(nil, iv, plaintext, additionalData)
	if len(sealed) < jweTagLength {
		return nil, fmt.Errorf("AEAD output is too short")
	}
	ciphertext := sealed[:len(sealed)-jweTagLength]
	tag := sealed[len(sealed)-jweTagLength:]

	return &FlatJWE{
		Protected:  protected,
		IV:         strictBase64URL.EncodeToString(iv),
		Ciphertext: strictBase64URL.EncodeToString(ciphertext),
		Tag:        strictBase64URL.EncodeToString(tag),
		AAD:        aadEncoded,
	}, nil
}

type parsedJWEHeader struct {
	algorithm         string
	contentEncryption string
	securityContextID string
}

func openJWE(jwe FlatJWE, policy ProtectionPolicy, expectedContextID string, sessionKey []byte) ([]byte, error) {
	if jwe.EncryptedKey != "" {
		return nil, reject(CodeProtectionPolicy, "key wrapping is not part of the negotiated profile", nil)
	}
	if err := rejectNonEmptyUnprotected(jwe.Unprotected, jwe.Header); err != nil {
		return nil, reject(CodeProtectionPolicy, err.Error(), err)
	}
	headerJSON, err := decodeBase64URL("JWE protected header", jwe.Protected)
	if err != nil {
		return nil, reject(CodeMalformedPayload, err.Error(), err)
	}
	header, err := parseJWEHeader(headerJSON)
	if err != nil {
		return nil, reject(CodeJWEHeaderInvalid, err.Error(), err)
	}
	if header.algorithm != policy.KeyManagement {
		return nil, reject(CodeProtectionPolicy, "JWE alg does not match negotiated key management", nil)
	}
	if header.contentEncryption != policy.ContentEncryption {
		return nil, reject(CodeProtectionPolicy, "JWE enc does not match negotiated content encryption", nil)
	}
	if header.securityContextID != expectedContextID {
		return nil, reject(CodeContextMismatch, "JWE context does not match expected security context", nil)
	}
	if _, err := contentKeySize(policy.ContentEncryption); err != nil {
		return nil, reject(CodeProtectionPolicy, err.Error(), err)
	}

	iv, err := decodeBase64URL("JWE iv", jwe.IV)
	if err != nil {
		return nil, reject(CodeMalformedPayload, err.Error(), err)
	}
	if len(iv) != jweIVLength {
		return nil, reject(CodeMalformedPayload, "JWE iv must be 12 bytes", nil)
	}
	ciphertext, err := decodeBase64URL("JWE ciphertext", jwe.Ciphertext)
	if err != nil {
		return nil, reject(CodeMalformedPayload, err.Error(), err)
	}
	tag, err := decodeBase64URL("JWE tag", jwe.Tag)
	if err != nil {
		return nil, reject(CodeMalformedPayload, err.Error(), err)
	}
	if len(tag) != jweTagLength {
		return nil, reject(CodeMalformedPayload, "JWE tag must be 16 bytes", nil)
	}
	aad, err := decodeBase64URL("JWE aad", jwe.AAD)
	if err != nil {
		return nil, reject(CodeMalformedPayload, err.Error(), err)
	}

	block, err := aes.NewCipher(sessionKey)
	if err != nil {
		return nil, reject(CodeConfigurationInvalid, "invalid session key", err)
	}
	gcm, err := cipher.NewGCM(block)
	if err != nil {
		return nil, reject(CodeConfigurationInvalid, "cannot initialize AES-GCM", err)
	}
	additionalData := []byte(jwe.Protected + "." + jwe.AAD)

	sealed := make([]byte, 0, len(ciphertext)+len(tag))
	sealed = append(sealed, ciphertext...)
	sealed = append(sealed, tag...)
	plaintext, err := gcm.Open(nil, iv, sealed, additionalData)
	if err != nil {
		return nil, reject(CodeIntegrityFailure, "JWE authentication failed", err)
	}
	// The decoded AAD is the authenticated integrity-protect block. Its JSON
	// validity is checked by the caller before use.
	_ = aad
	return plaintext, nil
}

func parseJWEHeader(data []byte) (parsedJWEHeader, error) {
	object, err := decodeJSONObject(data)
	if err != nil {
		return parsedJWEHeader{}, err
	}
	allowed := map[string]struct{}{
		"alg":               {},
		"enc":               {},
		"securityContextId": {},
		"n32fContextId":     {},
		"n32fMessageId":     {},
		"typ":               {},
	}
	if err := rejectUnknownHeaderMembers(object, allowed); err != nil {
		return parsedJWEHeader{}, err
	}
	algorithm, err := requiredHeaderString(object, "alg")
	if err != nil {
		return parsedJWEHeader{}, err
	}
	contentEncryption, err := requiredHeaderString(object, "enc")
	if err != nil {
		return parsedJWEHeader{}, err
	}
	contextID, err := contextIDFromHeader(object)
	if err != nil {
		return parsedJWEHeader{}, err
	}
	return parsedJWEHeader{
		algorithm:         algorithm,
		contentEncryption: contentEncryption,
		securityContextID: contextID,
	}, nil
}

type parsedJWSHeader struct {
	algorithm         JWSAlgorithm
	keyID             string
	ipxID             string
	securityContextID string
	sequence          uint64
}

func verifyJWS(protected string, payload string, signature []byte, expectedContextID string, credential *compiledIPX) (parsedJWSHeader, error) {
	headerJSON, err := decodeBase64URL("JWS protected header", protected)
	if err != nil {
		return parsedJWSHeader{}, err
	}
	header, err := parseJWSHeader(headerJSON)
	if err != nil {
		return parsedJWSHeader{}, err
	}
	if header.securityContextID != expectedContextID {
		return parsedJWSHeader{}, reject(CodeContextMismatch, "JWS context does not match expected security context", nil)
	}
	if header.keyID != credential.keyID {
		return parsedJWSHeader{}, reject(CodeUnknownIPXKey, "JWS kid does not identify the selected credential", nil)
	}
	if header.ipxID != "" && header.ipxID != credential.ipxID {
		return parsedJWSHeader{}, reject(CodeUnknownIPXKey, "JWS ipxId does not match credential", nil)
	}
	if header.algorithm != credential.algorithm {
		return parsedJWSHeader{}, reject(CodeSignatureInvalid, "JWS alg does not match credential algorithm", nil)
	}

	input := []byte(protected + "." + payload)
	switch credential.algorithm {
	case JWSHMACSHA256:
		if len(signature) != sha256.Size {
			return parsedJWSHeader{}, reject(CodeSignatureInvalid, "HS256 signature must be 32 bytes", nil)
		}
		mac := hmac.New(sha256.New, credential.hmacKey)
		_, _ = mac.Write(input)
		if !hmac.Equal(mac.Sum(nil), signature) {
			return parsedJWSHeader{}, reject(CodeSignatureInvalid, "HS256 signature mismatch", nil)
		}
	case JWSECDSAP256:
		if len(signature) != es256SignatureSize {
			return parsedJWSHeader{}, reject(CodeSignatureInvalid, "ES256 signature must be 64 bytes", nil)
		}
		digest := sha256.Sum256(input)
		r := new(big.Int).SetBytes(signature[:32])
		s := new(big.Int).SetBytes(signature[32:])
		if !ecdsa.Verify(credential.publicKey, digest[:], r, s) {
			return parsedJWSHeader{}, reject(CodeSignatureInvalid, "ES256 signature mismatch", nil)
		}
	default:
		return parsedJWSHeader{}, reject(CodeConfigurationInvalid, "unsupported credential algorithm", nil)
	}
	return header, nil
}

func parseJWSHeader(data []byte) (parsedJWSHeader, error) {
	object, err := decodeJSONObject(data)
	if err != nil {
		return parsedJWSHeader{}, err
	}
	allowed := map[string]struct{}{
		"alg":               {},
		"kid":               {},
		"ipxId":             {},
		"securityContextId": {},
		"n32fContextId":     {},
		"seq":               {},
		"typ":               {},
		"iat":               {},
		"n32fMessageId":     {},
	}
	if err := rejectUnknownHeaderMembers(object, allowed); err != nil {
		return parsedJWSHeader{}, err
	}
	algorithm, err := requiredHeaderString(object, "alg")
	if err != nil {
		return parsedJWSHeader{}, err
	}
	var parsedAlgorithm JWSAlgorithm
	switch algorithm {
	case string(JWSHMACSHA256):
		parsedAlgorithm = JWSHMACSHA256
	case string(JWSECDSAP256):
		parsedAlgorithm = JWSECDSAP256
	default:
		return parsedJWSHeader{}, fmt.Errorf("unsupported JWS algorithm %q", algorithm)
	}
	keyID, err := requiredHeaderString(object, "kid")
	if err != nil {
		return parsedJWSHeader{}, err
	}
	contextID, err := contextIDFromHeader(object)
	if err != nil {
		return parsedJWSHeader{}, err
	}
	sequence, err := requiredHeaderSequence(object)
	if err != nil {
		return parsedJWSHeader{}, err
	}
	ipxID := ""
	if raw, ok := object["ipxId"]; ok {
		ipxID, err = rawString(raw, "ipxId")
		if err != nil {
			return parsedJWSHeader{}, err
		}
		if ipxID == "" {
			return parsedJWSHeader{}, fmt.Errorf("ipxId is empty")
		}
	}
	return parsedJWSHeader{
		algorithm:         parsedAlgorithm,
		keyID:             keyID,
		ipxID:             ipxID,
		securityContextID: contextID,
		sequence:          sequence,
	}, nil
}

func decodeJSONObject(data []byte) (map[string]any, error) {
	value, err := decodeJSONValue(data)
	if err != nil {
		return nil, err
	}
	object, ok := value.(map[string]any)
	if !ok {
		return nil, fmt.Errorf("expected a JSON object")
	}
	return object, nil
}

func rejectUnknownHeaderMembers(object map[string]any, allowed map[string]struct{}) error {
	for key := range object {
		if _, ok := allowed[key]; !ok {
			return fmt.Errorf("unexpected protected-header member %q", key)
		}
	}
	return nil
}

func requiredHeaderString(object map[string]any, name string) (string, error) {
	raw, ok := object[name]
	if !ok {
		return "", fmt.Errorf("protected-header member %q is required", name)
	}
	value, err := rawString(raw, name)
	if err != nil {
		return "", err
	}
	if value == "" {
		return "", fmt.Errorf("protected-header member %q is empty", name)
	}
	return value, nil
}

func rawString(raw any, name string) (string, error) {
	value, ok := raw.(string)
	if !ok {
		return "", fmt.Errorf("protected-header member %q must be a string", name)
	}
	return value, nil
}

func contextIDFromHeader(object map[string]any) (string, error) {
	var contextID string
	for _, name := range []string{"securityContextId", "n32fContextId"} {
		raw, ok := object[name]
		if !ok {
			continue
		}
		value, err := rawString(raw, name)
		if err != nil {
			return "", err
		}
		if value == "" {
			return "", fmt.Errorf("%s is empty", name)
		}
		if contextID != "" && contextID != value {
			return "", fmt.Errorf("conflicting security context identifiers")
		}
		contextID = value
	}
	if contextID == "" {
		return "", fmt.Errorf("a security context identifier is required")
	}
	return contextID, nil
}

func requiredHeaderSequence(object map[string]any) (uint64, error) {
	raw, ok := object["seq"]
	if !ok {
		return 0, fmt.Errorf("protected-header member \"seq\" is required")
	}
	number, ok := raw.(json.Number)
	if !ok {
		return 0, fmt.Errorf("protected-header seq must be an integer")
	}
	text := string(number)
	if text == "" || text[0] == '-' || text[0] == '+' || bytes.ContainsAny([]byte(text), ".eE") {
		return 0, fmt.Errorf("protected-header seq must be a positive integer")
	}
	sequence, err := strconv.ParseUint(text, 10, 64)
	if err != nil || sequence == 0 {
		return 0, fmt.Errorf("protected-header seq must be a positive integer")
	}
	return sequence, nil
}

func rejectNonEmptyUnprotected(values ...json.RawMessage) error {
	for _, value := range values {
		if len(value) == 0 {
			continue
		}
		trimmed := bytes.TrimSpace(value)
		if bytes.Equal(trimmed, []byte("null")) || bytes.Equal(trimmed, []byte("{}")) {
			continue
		}
		return fmt.Errorf("unprotected JOSE headers are not accepted")
	}
	return nil
}
