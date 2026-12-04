package prins

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/json"
	"fmt"
	"testing"
)

const (
	testContextA = "ctx-roam-a"
	testContextB = "ctx-roam-b"
)

var (
	testRouteA = "/clearTextEncapsulatedMessage/headers/3gpp-Sbi-Target-apiRoot"
	testRouteB = "/clearTextEncapsulatedMessage/headers/3gpp-Sbi-Originating-apiRoot"
	testDoc    = []byte(`{
		"metaData": {
			"n32fContextId": "ctx-roam-a",
			"n32fMessageId": "msg-001"
		},
		"clearTextEncapsulatedMessage": {
			"headers": {
				"3gpp-Sbi-Target-apiRoot": "https://old.example",
				"3gpp-Sbi-Originating-apiRoot": "https://origin.example"
			},
			"payload": {"nfStatus": "REGISTERED"}
		},
		"supi": "imsi-001010123456789",
		"authenticationVectors": {
			"rand": "00112233445566778899aabbccddeeff",
			"autn": "0102030405060708090a0b0c0d0e0f10"
		}
	}`)
	testCipherBlock = []byte(`{"dataToEncrypt":[{"index":7,"value":"protect-me"}]}`)
)

func TestVerifyLegalIPXModifications(t *testing.T) {
	sessionKey := bytes.Repeat([]byte{0x11}, 32)
	hmacKey := bytes.Repeat([]byte{0x22}, 32)
	ecdsaKey := mustP256Key(t)

	config := Config{
		Contexts: map[string]ContextConfig{
			testContextA: {
				Protection:     ProtectionPolicy{KeyManagement: "dir", ContentEncryption: "A256GCM"},
				SessionKey:     sessionKey,
				SequenceWindow: 8,
				IPX: map[string]IPXCredential{
					"ipx-a": {
						Algorithm: JWSHMACSHA256,
						HMACKey:   hmacKey,
						ModificationPolicy: ModificationPolicy{Whitelist: []WhitelistEntry{{
							Path:       testRouteA,
							Operations: []PatchOp{PatchReplace},
						}}},
					},
					"ipx-b": {
						Algorithm:      JWSECDSAP256,
						ECDSAPublicKey: &ecdsaKey.PublicKey,
						ModificationPolicy: ModificationPolicy{Whitelist: []WhitelistEntry{{
							Path:       testRouteB,
							Operations: []PatchOp{PatchReplace},
						}}},
					},
				},
			},
		},
	}
	verifier, err := NewVerifier(config)
	if err != nil {
		t.Fatalf("NewVerifier: %v", err)
	}

	operationsA := []PatchOperation{{
		Op:    PatchReplace,
		Path:  testRouteA,
		Value: json.RawMessage(`"https://new.example"`),
	}}
	operationsB := []PatchOperation{{
		Op:    PatchReplace,
		Path:  testRouteB,
		Value: json.RawMessage(`"https://new-origin.example"`),
	}}
	modA := signTestJWS(t, JWSHMACSHA256, "ipx-a", testContextA, 1, operationsA, hmacKey, nil)
	modB := signTestJWS(t, JWSECDSAP256, "ipx-b", testContextA, 1, operationsB, nil, ecdsaKey)

	raw := makeTestEnvelope(t, sessionKey, ProtectionPolicy{KeyManagement: "dir", ContentEncryption: "A256GCM"},
		testContextA, testDoc, testCipherBlock, []FlatJWS{modA, modB})
	verified, err := verifier.Verify(raw, testContextA)
	if err != nil {
		t.Fatalf("Verify: %v", err)
	}
	if len(verified.Modifications) != 2 {
		t.Fatalf("got %d verified modifications, want 2", len(verified.Modifications))
	}
	if verified.Modifications[0].IPXID != "ipx-a" || verified.Modifications[1].IPXID != "ipx-b" {
		t.Fatalf("unexpected IPX identities: %+v", verified.Modifications)
	}

	var reconstructed map[string]any
	if err := json.Unmarshal(verified.Reconstructed, &reconstructed); err != nil {
		t.Fatalf("decode reconstructed document: %v", err)
	}
	headers := reconstructed["clearTextEncapsulatedMessage"].(map[string]any)["headers"].(map[string]any)
	if headers["3gpp-Sbi-Target-apiRoot"] != "https://new.example" {
		t.Fatalf("route A was not rewritten: %v", headers)
	}
	if headers["3gpp-Sbi-Originating-apiRoot"] != "https://new-origin.example" {
		t.Fatalf("route B was not rewritten: %v", headers)
	}
}

func TestAuthenticatedBlocksCanBeDerivedFromJWE(t *testing.T) {
	sessionKey := bytes.Repeat([]byte{0x15}, 32)
	hmacKey := bytes.Repeat([]byte{0x16}, 32)
	verifier, err := NewVerifier(testHMACConfig(sessionKey, hmacKey, testRouteA, 8))
	if err != nil {
		t.Fatalf("NewVerifier: %v", err)
	}
	jwe, err := sealJWE(sessionKey, ProtectionPolicy{KeyManagement: "dir", ContentEncryption: "A256GCM"},
		testContextA, testDoc, testCipherBlock)
	if err != nil {
		t.Fatalf("sealJWE: %v", err)
	}
	operation := PatchOperation{Op: PatchReplace, Path: testRouteA, Value: json.RawMessage(`"https://new.example"`)}
	modification := signTestJWS(t, JWSHMACSHA256, "ipx-a", testContextA, 1, []PatchOperation{operation}, hmacKey, nil)
	raw, err := json.Marshal(ProtectedPayload{
		SecurityContextID: testContextA,
		ReformattedData:   *jwe,
		ModificationsBlock: []FlatJWS{
			modification,
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	verified, err := verifier.Verify(raw, testContextA)
	if err != nil {
		t.Fatalf("Verify embedded JWE blocks: %v", err)
	}
	var integrityBlock map[string]any
	if err := json.Unmarshal(verified.IntegrityBlock, &integrityBlock); err != nil {
		t.Fatal(err)
	}
	if integrityBlock["supi"] != "imsi-001010123456789" {
		t.Fatalf("derived integrity block is wrong: %v", integrityBlock)
	}
}

func TestUnauthorizedPointersAreRejected(t *testing.T) {
	sessionKey := bytes.Repeat([]byte{0x31}, 32)
	hmacKey := bytes.Repeat([]byte{0x32}, 32)

	tests := []struct {
		name string
		op   PatchOperation
		code ErrorCode
	}{
		{
			name: "SUPI replace",
			op:   PatchOperation{Op: PatchReplace, Path: "/clearTextEncapsulatedMessage/supi", Value: json.RawMessage(`"imsi-evil"`)},
			code: CodeSensitiveField,
		},
		{
			name: "authentication vector add",
			op:   PatchOperation{Op: PatchAdd, Path: "/clearTextEncapsulatedMessage/authenticationVectors/new", Value: json.RawMessage(`"secret"`)},
			code: CodeSensitiveField,
		},
		{
			name: "SUPI remove",
			op:   PatchOperation{Op: PatchRemove, Path: "/clearTextEncapsulatedMessage/supi"},
			code: CodeSensitiveField,
		},
		{
			name: "N32-f context ID rewrite",
			op:   PatchOperation{Op: PatchReplace, Path: "/metaData/n32fContextId", Value: json.RawMessage(`"ctx-evil"`)},
			code: CodeSensitiveField,
		},
		{
			name: "escaped slash into sensitive field",
			op:   PatchOperation{Op: PatchReplace, Path: "/clearTextEncapsulatedMessage~1supi", Value: json.RawMessage(`"imsi-evil"`)},
			code: CodeSensitiveField,
		},
		{
			name: "escaped authentication path segment",
			op: PatchOperation{Op: PatchReplace,
				Path:  "/clearTextEncapsulatedMessage~1authenticationVectors/rand",
				Value: json.RawMessage(`"0011"`)},
			code: CodeSensitiveField,
		},
		{
			name: "dot-dot traversal",
			op:   PatchOperation{Op: PatchReplace, Path: testRouteA + "~1..~1..~1supi", Value: json.RawMessage(`"imsi-evil"`)},
			code: CodeInvalidPointer,
		},
		{
			name: "percent encoded slash",
			op:   PatchOperation{Op: PatchReplace, Path: testRouteA + "%2Fsupi", Value: json.RawMessage(`"imsi-evil"`)},
			code: CodeInvalidPointer,
		},
		{
			name: "tilde-zero alternate spelling",
			op:   PatchOperation{Op: PatchReplace, Path: testRouteA + "~01", Value: json.RawMessage(`"https://evil.example"`)},
			code: CodePolicyViolation,
		},
		{
			name: "wrong operation for whitelist",
			op:   PatchOperation{Op: PatchRemove, Path: testRouteA},
			code: CodePolicyViolation,
		},
	}

	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			config := testHMACConfig(sessionKey, hmacKey, testRouteA, 8)
			verifier, err := NewVerifier(config)
			if err != nil {
				t.Fatalf("NewVerifier: %v", err)
			}
			modification := signTestJWS(t, JWSHMACSHA256, "ipx-a", testContextA, 1,
				[]PatchOperation{test.op}, hmacKey, nil)
			raw := makeTestEnvelope(t, sessionKey, ProtectionPolicy{KeyManagement: "dir", ContentEncryption: "A256GCM"},
				testContextA, testDoc, testCipherBlock, []FlatJWS{modification})
			_, err = verifier.Verify(raw, testContextA)
			if got := ErrorCodeOf(err); got != test.code {
				t.Fatalf("Verify error code = %q, want %q (err=%v)", got, test.code, err)
			}
		})
	}
}

func TestAllowedPathCannotInjectSensitiveValue(t *testing.T) {
	sessionKey := bytes.Repeat([]byte{0x35}, 32)
	hmacKey := bytes.Repeat([]byte{0x36}, 32)
	verifier, err := NewVerifier(testHMACConfig(sessionKey, hmacKey, testRouteA, 8))
	if err != nil {
		t.Fatalf("NewVerifier: %v", err)
	}
	operation := PatchOperation{
		Op:    PatchReplace,
		Path:  testRouteA,
		Value: json.RawMessage(`{"supi":"imsi-evil"}`),
	}
	modification := signTestJWS(t, JWSHMACSHA256, "ipx-a", testContextA, 1,
		[]PatchOperation{operation}, hmacKey, nil)
	raw := makeTestEnvelope(t, sessionKey, ProtectionPolicy{KeyManagement: "dir", ContentEncryption: "A256GCM"},
		testContextA, testDoc, testCipherBlock, []FlatJWS{modification})
	_, err = verifier.Verify(raw, testContextA)
	if got := ErrorCodeOf(err); got != CodeSensitiveField {
		t.Fatalf("sensitive value injection error = %q, want %q (err=%v)", got, CodeSensitiveField, err)
	}
}

func TestPolicyCannotWhitelistSensitiveAncestor(t *testing.T) {
	sessionKey := bytes.Repeat([]byte{0x41}, 32)
	hmacKey := bytes.Repeat([]byte{0x42}, 32)
	config := testHMACConfig(sessionKey, hmacKey, "/clearTextEncapsulatedMessage", 8)
	verifier, err := NewVerifier(config)
	if err != nil {
		t.Fatalf("NewVerifier: %v", err)
	}
	replacement, err := json.Marshal(map[string]any{"supi": "imsi-evil"})
	if err != nil {
		t.Fatal(err)
	}
	operation := PatchOperation{
		Op:    PatchReplace,
		Path:  "/clearTextEncapsulatedMessage",
		Value: replacement,
	}
	modification := signTestJWS(t, JWSHMACSHA256, "ipx-a", testContextA, 1,
		[]PatchOperation{operation}, hmacKey, nil)
	raw := makeTestEnvelope(t, sessionKey, ProtectionPolicy{KeyManagement: "dir", ContentEncryption: "A256GCM"},
		testContextA, testDoc, testCipherBlock, []FlatJWS{modification})
	_, err = verifier.Verify(raw, testContextA)
	if got := ErrorCodeOf(err); got != CodeSensitiveField {
		t.Fatalf("ancestor overwrite error code = %q, want %q (err=%v)", got, CodeSensitiveField, err)
	}
}

func TestReplayAndSlidingWindow(t *testing.T) {
	sessionKey := bytes.Repeat([]byte{0x51}, 32)
	hmacKey := bytes.Repeat([]byte{0x52}, 32)
	verifier, err := NewVerifier(testHMACConfig(sessionKey, hmacKey, testRouteA, 4))
	if err != nil {
		t.Fatalf("NewVerifier: %v", err)
	}
	operations := []PatchOperation{{
		Op:    PatchReplace,
		Path:  testRouteA,
		Value: json.RawMessage(`"https://new.example"`),
	}}

	raw7 := makeSignedEnvelope(t, sessionKey, hmacKey, 7, operations)
	if _, err := verifier.Verify(raw7, testContextA); err != nil {
		t.Fatalf("first sequence 7 rejected: %v", err)
	}
	if _, err := verifier.Verify(raw7, testContextA); ErrorCodeOf(err) != CodeReplayDetected {
		t.Fatalf("replayed sequence 7 error = %q, want %q (err=%v)", ErrorCodeOf(err), CodeReplayDetected, err)
	}

	raw20 := makeSignedEnvelope(t, sessionKey, hmacKey, 20, operations)
	if _, err := verifier.Verify(raw20, testContextA); err != nil {
		t.Fatalf("sequence 20 rejected: %v", err)
	}
	raw16 := makeSignedEnvelope(t, sessionKey, hmacKey, 16, operations)
	if _, err := verifier.Verify(raw16, testContextA); ErrorCodeOf(err) != CodeSequenceOutOfWindow {
		t.Fatalf("sequence 16 error = %q, want %q (err=%v)", ErrorCodeOf(err), CodeSequenceOutOfWindow, err)
	}
}

func TestFailedMessageDoesNotConsumeSequence(t *testing.T) {
	sessionKey := bytes.Repeat([]byte{0x61}, 32)
	hmacKey := bytes.Repeat([]byte{0x62}, 32)
	verifier, err := NewVerifier(testHMACConfig(sessionKey, hmacKey, testRouteA, 8))
	if err != nil {
		t.Fatalf("NewVerifier: %v", err)
	}
	bad := []PatchOperation{{
		Op:    PatchReplace,
		Path:  "/supi",
		Value: json.RawMessage(`"imsi-evil"`),
	}}
	badRaw := makeSignedEnvelope(t, sessionKey, hmacKey, 9, bad)
	if _, err := verifier.Verify(badRaw, testContextA); ErrorCodeOf(err) != CodeSensitiveField {
		t.Fatalf("bad modification error = %q (err=%v)", ErrorCodeOf(err), err)
	}

	good := []PatchOperation{{
		Op:    PatchReplace,
		Path:  testRouteA,
		Value: json.RawMessage(`"https://new.example"`),
	}}
	goodRaw := makeSignedEnvelope(t, sessionKey, hmacKey, 9, good)
	if _, err := verifier.Verify(goodRaw, testContextA); err != nil {
		t.Fatalf("sequence was consumed by rejected message: %v", err)
	}
}

func TestContextBindingAndIndependentWindows(t *testing.T) {
	keyA := bytes.Repeat([]byte{0x71}, 32)
	keyB := bytes.Repeat([]byte{0x72}, 32)
	hmacA := bytes.Repeat([]byte{0x73}, 32)
	hmacB := bytes.Repeat([]byte{0x74}, 32)
	config := Config{
		Contexts: map[string]ContextConfig{
			testContextA: contextWithHMAC(keyA, hmacA, testRouteA, 4),
			testContextB: contextWithHMAC(keyB, hmacB, testRouteA, 4),
		},
	}
	verifier, err := NewVerifier(config)
	if err != nil {
		t.Fatalf("NewVerifier: %v", err)
	}
	operations := []PatchOperation{{
		Op:    PatchReplace,
		Path:  testRouteA,
		Value: json.RawMessage(`"https://new.example"`),
	}}
	rawA := makeTestEnvelope(t, keyA, ProtectionPolicy{KeyManagement: "dir", ContentEncryption: "A256GCM"},
		testContextA, testDoc, testCipherBlock,
		[]FlatJWS{signTestJWS(t, JWSHMACSHA256, "ipx-a", testContextA, 1, operations, hmacA, nil)})
	rawB := makeTestEnvelope(t, keyB, ProtectionPolicy{KeyManagement: "dir", ContentEncryption: "A256GCM"},
		testContextB, bytes.Replace(testDoc, []byte(testContextA), []byte(testContextB), 1), testCipherBlock,
		[]FlatJWS{signTestJWS(t, JWSHMACSHA256, "ipx-a", testContextB, 1, operations, hmacB, nil)})

	if _, err := verifier.Verify(rawA, testContextA); err != nil {
		t.Fatalf("context A sequence 1: %v", err)
	}
	if _, err := verifier.Verify(rawB, testContextB); err != nil {
		t.Fatalf("context B independent sequence 1: %v", err)
	}
	if _, err := verifier.Verify(rawB, testContextA); ErrorCodeOf(err) != CodeContextMismatch {
		t.Fatalf("cross-context message error = %q, want %q (err=%v)", ErrorCodeOf(err), CodeContextMismatch, err)
	}

	wrongMetadataDoc := bytes.Replace(testDoc, []byte(testContextA), []byte(testContextB), 1)
	rawWrongMetadata := makeTestEnvelope(t, keyA, ProtectionPolicy{KeyManagement: "dir", ContentEncryption: "A256GCM"},
		testContextA, wrongMetadataDoc, testCipherBlock,
		[]FlatJWS{signTestJWS(t, JWSHMACSHA256, "ipx-a", testContextA, 2, operations, hmacA, nil)})
	if _, err := verifier.Verify(rawWrongMetadata, testContextA); ErrorCodeOf(err) != CodeContextMismatch {
		t.Fatalf("embedded metadata context error = %q, want %q (err=%v)",
			ErrorCodeOf(err), CodeContextMismatch, err)
	}
}

func TestJWSContextCannotBeCrossed(t *testing.T) {
	keyA := bytes.Repeat([]byte{0x81}, 32)
	hmacA := bytes.Repeat([]byte{0x82}, 32)
	verifier, err := NewVerifier(testHMACConfig(keyA, hmacA, testRouteA, 4))
	if err != nil {
		t.Fatalf("NewVerifier: %v", err)
	}
	operations := []PatchOperation{{
		Op:    PatchReplace,
		Path:  testRouteA,
		Value: json.RawMessage(`"https://new.example"`),
	}}
	foreignJWS := signTestJWS(t, JWSHMACSHA256, "ipx-a", testContextB, 1, operations, hmacA, nil)
	raw := makeTestEnvelope(t, keyA, ProtectionPolicy{KeyManagement: "dir", ContentEncryption: "A256GCM"},
		testContextA, testDoc, testCipherBlock, []FlatJWS{foreignJWS})
	_, err = verifier.Verify(raw, testContextA)
	if got := ErrorCodeOf(err); got != CodeContextMismatch {
		t.Fatalf("foreign JWS context error = %q, want %q (err=%v)", got, CodeContextMismatch, err)
	}
}

func TestProtectedBlockTamperAndUnsignedPatch(t *testing.T) {
	key := bytes.Repeat([]byte{0x91}, 32)
	hmacKey := bytes.Repeat([]byte{0x92}, 32)
	verifier, err := NewVerifier(testHMACConfig(key, hmacKey, testRouteA, 4))
	if err != nil {
		t.Fatalf("NewVerifier: %v", err)
	}

	operations := []PatchOperation{{
		Op:    PatchReplace,
		Path:  testRouteA,
		Value: json.RawMessage(`"https://new.example"`),
	}}
	modification := signTestJWS(t, JWSHMACSHA256, "ipx-a", testContextA, 1, operations, hmacKey, nil)
	raw := makeTestEnvelope(t, key, ProtectionPolicy{KeyManagement: "dir", ContentEncryption: "A256GCM"},
		testContextA, testDoc, testCipherBlock, []FlatJWS{modification})

	var payload ProtectedPayload
	if err := json.Unmarshal(raw, &payload); err != nil {
		t.Fatal(err)
	}

	t.Run("authenticated AAD changed outside JWE", func(t *testing.T) {
		tampered := payload
		tampered.DataToIntegrityProtectBlock = append(json.RawMessage(nil), testDoc...)
		tampered.DataToIntegrityProtectBlock = bytes.Replace(
			tampered.DataToIntegrityProtectBlock, []byte(`"msg-001"`), []byte(`"msg-evil"`), 1)
		rawTampered := marshalPayload(t, tampered)
		_, err := verifier.Verify(rawTampered, testContextA)
		if got := ErrorCodeOf(err); got != CodeIntegrityFailure {
			t.Fatalf("AAD tamper error = %q, want %q (err=%v)", got, CodeIntegrityFailure, err)
		}
	})

	t.Run("cipher block changed outside JWE", func(t *testing.T) {
		tampered := payload
		tampered.DataToIntegrityProtectAndCipherBlock = []byte(`{"dataToEncrypt":[{"index":7,"value":"evil"}]}`)
		rawTampered := marshalPayload(t, tampered)
		_, err := verifier.Verify(rawTampered, testContextA)
		if got := ErrorCodeOf(err); got != CodeIntegrityFailure {
			t.Fatalf("cipher block tamper error = %q, want %q (err=%v)", got, CodeIntegrityFailure, err)
		}
	})

	t.Run("JWE tag tamper", func(t *testing.T) {
		tampered := payload
		rawTag, err := decodeBase64URL("tag", tampered.ReformattedData.Tag)
		if err != nil {
			t.Fatal(err)
		}
		rawTag[0] ^= 0x80
		tampered.ReformattedData.Tag = strictBase64URL.EncodeToString(rawTag)
		rawTampered := marshalPayload(t, tampered)
		_, err = verifier.Verify(rawTampered, testContextA)
		if got := ErrorCodeOf(err); got != CodeIntegrityFailure {
			t.Fatalf("tag tamper error = %q, want %q (err=%v)", got, CodeIntegrityFailure, err)
		}
	})

	t.Run("payload changed under old signature", func(t *testing.T) {
		tampered := payload
		evilOperations := []PatchOperation{{
			Op:    PatchReplace,
			Path:  testRouteA,
			Value: json.RawMessage(`"https://evil.example"`),
		}}
		evilPayload, err := json.Marshal(evilOperations)
		if err != nil {
			t.Fatal(err)
		}
		tampered.ModificationsBlock[0].Payload = strictBase64URL.EncodeToString(evilPayload)
		rawTampered := marshalPayload(t, tampered)
		_, err = verifier.Verify(rawTampered, testContextA)
		if got := ErrorCodeOf(err); got != CodeSignatureInvalid {
			t.Fatalf("signed-payload tamper error = %q, want %q (err=%v)", got, CodeSignatureInvalid, err)
		}
	})

	t.Run("unsigned modification", func(t *testing.T) {
		tampered := payload
		tampered.ModificationsBlock[0].Signature = ""
		rawTampered := marshalPayload(t, tampered)
		_, err := verifier.Verify(rawTampered, testContextA)
		if got := ErrorCodeOf(err); got != CodeUnsignedModification {
			t.Fatalf("unsigned modification error = %q, want %q (err=%v)", got, CodeUnsignedModification, err)
		}
	})
}

func testHMACConfig(sessionKey, hmacKey []byte, path string, window uint64) Config {
	return Config{Contexts: map[string]ContextConfig{
		testContextA: contextWithHMAC(sessionKey, hmacKey, path, window),
	}}
}

func contextWithHMAC(sessionKey, hmacKey []byte, path string, window uint64) ContextConfig {
	return ContextConfig{
		Protection:     ProtectionPolicy{KeyManagement: "dir", ContentEncryption: "A256GCM"},
		SessionKey:     sessionKey,
		SequenceWindow: window,
		IPX: map[string]IPXCredential{
			"ipx-a": {
				Algorithm: JWSHMACSHA256,
				HMACKey:   hmacKey,
				ModificationPolicy: ModificationPolicy{Whitelist: []WhitelistEntry{{
					Path:       path,
					Operations: []PatchOp{PatchReplace},
				}}},
			},
		},
	}
}

func makeSignedEnvelope(t *testing.T, sessionKey, hmacKey []byte, sequence uint64, operations []PatchOperation) []byte {
	t.Helper()
	modification := signTestJWS(t, JWSHMACSHA256, "ipx-a", testContextA, sequence, operations, hmacKey, nil)
	return makeTestEnvelope(t, sessionKey, ProtectionPolicy{KeyManagement: "dir", ContentEncryption: "A256GCM"},
		testContextA, testDoc, testCipherBlock, []FlatJWS{modification})
}

func makeTestEnvelope(t *testing.T, sessionKey []byte, protection ProtectionPolicy, contextID string,
	integrityBlock, cipherBlock []byte, modifications []FlatJWS) []byte {
	t.Helper()
	jwe, err := sealJWE(sessionKey, protection, contextID, integrityBlock, cipherBlock)
	if err != nil {
		t.Fatalf("sealJWE: %v", err)
	}
	payload := ProtectedPayload{
		SecurityContextID:                    contextID,
		ReformattedData:                      *jwe,
		DataToIntegrityProtectBlock:          append(json.RawMessage(nil), integrityBlock...),
		DataToIntegrityProtectAndCipherBlock: append(json.RawMessage(nil), cipherBlock...),
		ModificationsBlock:                   modifications,
	}
	raw, err := json.Marshal(payload)
	if err != nil {
		t.Fatalf("marshal envelope: %v", err)
	}
	return raw
}

func marshalPayload(t *testing.T, payload ProtectedPayload) []byte {
	t.Helper()
	raw, err := json.Marshal(payload)
	if err != nil {
		t.Fatalf("marshal payload: %v", err)
	}
	return raw
}

func signTestJWS(t *testing.T, algorithm JWSAlgorithm, keyID, contextID string, sequence uint64,
	operations []PatchOperation, hmacKey []byte, privateKey *ecdsa.PrivateKey) FlatJWS {
	t.Helper()
	header := map[string]any{
		"alg":               string(algorithm),
		"kid":               keyID,
		"ipxId":             keyID,
		"securityContextId": contextID,
		"seq":               sequence,
	}
	protectedJSON, err := json.Marshal(header)
	if err != nil {
		t.Fatal(err)
	}
	payloadJSON, err := json.Marshal(operations)
	if err != nil {
		t.Fatal(err)
	}
	protected := strictBase64URL.EncodeToString(protectedJSON)
	payload := strictBase64URL.EncodeToString(payloadJSON)
	input := []byte(protected + "." + payload)

	var signature []byte
	switch algorithm {
	case JWSHMACSHA256:
		mac := hmac.New(sha256.New, hmacKey)
		_, _ = mac.Write(input)
		signature = mac.Sum(nil)
	case JWSECDSAP256:
		digest := sha256.Sum256(input)
		r, s, err := ecdsa.Sign(rand.Reader, privateKey, digest[:])
		if err != nil {
			t.Fatal(err)
		}
		signature = make([]byte, es256SignatureSize)
		r.FillBytes(signature[:32])
		s.FillBytes(signature[32:])
	default:
		t.Fatalf("unsupported test algorithm %q", algorithm)
	}
	return FlatJWS{
		Protected: protected,
		Payload:   payload,
		Signature: strictBase64URL.EncodeToString(signature),
	}
}

func mustP256Key(t *testing.T) *ecdsa.PrivateKey {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("GenerateKey: %v", err)
	}
	return key
}

func TestJSONPointerEscapesDecodeOnce(t *testing.T) {
	tokens, err := parseJSONPointer("/a~1b/~0c")
	if err != nil {
		t.Fatal(err)
	}
	if len(tokens) != 2 || tokens[0] != "a/b" || tokens[1] != "~c" {
		t.Fatalf("unexpected tokens: %#v", tokens)
	}
	tokens, err = parseJSONPointer("/a~01")
	if err != nil {
		t.Fatal(err)
	}
	if tokens[0] != "a~1" {
		t.Fatalf("~01 must decode once to a~1, got %q", tokens[0])
	}
}

func TestBadES256SignatureRejected(t *testing.T) {
	key := bytes.Repeat([]byte{0xa1}, 32)
	hmacKey := bytes.Repeat([]byte{0xa2}, 32)
	ecdsaKey := mustP256Key(t)
	config := testHMACConfig(key, hmacKey, testRouteA, 8)
	context := config.Contexts[testContextA]
	delete(context.IPX, "ipx-a")
	context.IPX["ipx-b"] = IPXCredential{
		Algorithm:      JWSECDSAP256,
		ECDSAPublicKey: &ecdsaKey.PublicKey,
		ModificationPolicy: ModificationPolicy{Whitelist: []WhitelistEntry{{
			Path:       testRouteA,
			Operations: []PatchOp{PatchReplace},
		}}},
	}
	config.Contexts[testContextA] = context
	verifier, err := NewVerifier(config)
	if err != nil {
		t.Fatalf("NewVerifier: %v", err)
	}
	operations := []PatchOperation{{Op: PatchReplace, Path: testRouteA, Value: json.RawMessage(`"https://new.example"`)}}
	modification := signTestJWS(t, JWSECDSAP256, "ipx-b", testContextA, 1, operations, nil, ecdsaKey)
	signature, err := decodeBase64URL("sig", modification.Signature)
	if err != nil {
		t.Fatal(err)
	}
	signature[7] ^= 0x01
	modification.Signature = strictBase64URL.EncodeToString(signature)
	raw := makeTestEnvelope(t, key, ProtectionPolicy{KeyManagement: "dir", ContentEncryption: "A256GCM"},
		testContextA, testDoc, testCipherBlock, []FlatJWS{modification})
	_, err = verifier.Verify(raw, testContextA)
	if got := ErrorCodeOf(err); got != CodeSignatureInvalid {
		t.Fatalf("ES256 tamper error = %q, want %q (err=%v)", got, CodeSignatureInvalid, err)
	}
}

func TestUnsupportedJSONPatchOperationRejected(t *testing.T) {
	key := bytes.Repeat([]byte{0xb1}, 32)
	hmacKey := bytes.Repeat([]byte{0xb2}, 32)
	verifier, err := NewVerifier(testHMACConfig(key, hmacKey, testRouteA, 8))
	if err != nil {
		t.Fatalf("NewVerifier: %v", err)
	}
	operation := PatchOperation{Op: PatchOp("move"), Path: testRouteA}
	modification := signTestJWS(t, JWSHMACSHA256, "ipx-a", testContextA, 1,
		[]PatchOperation{operation}, hmacKey, nil)
	raw := makeTestEnvelope(t, key, ProtectionPolicy{KeyManagement: "dir", ContentEncryption: "A256GCM"},
		testContextA, testDoc, testCipherBlock, []FlatJWS{modification})
	_, err = verifier.Verify(raw, testContextA)
	if got := ErrorCodeOf(err); got != CodeUnsupportedOperation {
		t.Fatalf("unsupported operation error = %q, want %q (err=%v)", got, CodeUnsupportedOperation, err)
	}
}

func TestDuplicateJSONKeysRejected(t *testing.T) {
	err := validateJSON([]byte(`{"supi":"a","supi":"b"}`))
	if err == nil {
		t.Fatal("duplicate JSON keys unexpectedly accepted")
	}
}

func ExampleVerifier_Verify() {
	// Production code supplies key material from the N32-c negotiation. This
	// example intentionally only documents the call shape.
	fmt.Println("verifier, err := prins.NewVerifier(config)")
	fmt.Println("verified, err := verifier.Verify(rawJSON, securityContextID)")
	// Output:
	// verifier, err := prins.NewVerifier(config)
	// verified, err := verifier.Verify(rawJSON, securityContextID)
}
