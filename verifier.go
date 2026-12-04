package prins

import (
	"encoding/json"
	"errors"
	"fmt"
	"sync"
)

// Verifier validates protected N32-f messages for a fixed set of negotiated
// security contexts. It is safe for concurrent use. Context or policy
// renegotiation requires constructing a new Verifier.
type Verifier struct {
	contexts                  map[string]*compiledContext
	maxPayloadBytes           int
	maxModifications          int
	maxPatchesPerModification int

	mu      sync.Mutex
	windows map[sequenceKey]*sequenceWindow
}

type sequenceKey struct {
	contextID string
	ipxID     string
}

type sequenceWindow struct {
	size uint64
	high uint64
	seen map[uint64]struct{}
}

// NewVerifier compiles and validates immutable verifier configuration.
func NewVerifier(config Config) (*Verifier, error) {
	contexts, maxPayloadBytes, maxModifications, maxPatches, err := compileConfig(config)
	if err != nil {
		return nil, err
	}
	return &Verifier{
		contexts:                  contexts,
		maxPayloadBytes:           maxPayloadBytes,
		maxModifications:          maxModifications,
		maxPatchesPerModification: maxPatches,
		windows:                   make(map[sequenceKey]*sequenceWindow),
	}, nil
}

// Verify parses a protected N32-f payload, authenticates the SEPP-to-SEPP JWE,
// authenticates each IPX modification, enforces the negotiated pointer policy
// and commits the per-channel sequence numbers only after every check passes.
func (v *Verifier) Verify(raw []byte, expectedContextID string) (*VerifiedMessage, error) {
	if expectedContextID == "" {
		return nil, reject(CodeContextMismatch, "expected security context ID is empty", nil)
	}
	if len(raw) > v.maxPayloadBytes {
		return nil, reject(CodePayloadTooLarge, "protected payload exceeds configured limit", nil)
	}

	var payload ProtectedPayload
	if err := unmarshalStrict(raw, &payload); err != nil {
		return nil, reject(CodeMalformedPayload, "invalid N32-f JSON", err)
	}
	if payload.SecurityContextID != expectedContextID {
		return nil, reject(CodeContextMismatch, "envelope context does not match expected context", nil)
	}
	context, ok := v.contexts[expectedContextID]
	if !ok {
		return nil, reject(CodeUnknownContext, "no negotiated configuration for security context", nil)
	}
	if payload.ReformattedData.Protected == "" {
		return nil, reject(CodeMalformedPayload, "protected payload is missing reformattedData", nil)
	}
	if len(payload.DataToIntegrityProtectBlock) > 0 {
		if err := validateJSON(payload.DataToIntegrityProtectBlock); err != nil {
			return nil, reject(CodeMalformedPayload, "integrity-protect block is invalid JSON", err)
		}
	}
	if len(payload.DataToIntegrityProtectAndCipherBlock) > 0 {
		if err := validateJSON(payload.DataToIntegrityProtectAndCipherBlock); err != nil {
			return nil, reject(CodeMalformedPayload, "encrypted block is invalid JSON", err)
		}
	}
	if len(payload.ModificationsBlock) > v.maxModifications {
		return nil, reject(CodeTooManyModifications, "modification count exceeds configured limit", nil)
	}

	plaintext, err := openJWE(payload.ReformattedData, context.protection, expectedContextID, context.sessionKey)
	if err != nil {
		return nil, err
	}
	if err := validateJSON(plaintext); err != nil {
		return nil, reject(CodeMalformedPayload, "decrypted block is invalid JSON", err)
	}

	aad, err := decodeBase64URL("JWE aad", payload.ReformattedData.AAD)
	if err != nil {
		return nil, reject(CodeMalformedPayload, err.Error(), err)
	}
	if err := validateJSON(aad); err != nil {
		return nil, reject(CodeMalformedPayload, "authenticated AAD is invalid JSON", err)
	}

	integrityBlock := aad
	cipherBlock := plaintext
	if len(payload.DataToIntegrityProtectBlock) > 0 {
		equal, err := jsonSemanticEqual(aad, payload.DataToIntegrityProtectBlock)
		if err != nil {
			return nil, reject(CodeMalformedPayload, "authenticated AAD is invalid JSON", err)
		}
		if !equal {
			return nil, reject(CodeIntegrityFailure, "top-level integrity block does not match authenticated AAD", nil)
		}
		integrityBlock = payload.DataToIntegrityProtectBlock
	}
	if len(payload.DataToIntegrityProtectAndCipherBlock) > 0 {
		equal, err := jsonSemanticEqual(plaintext, payload.DataToIntegrityProtectAndCipherBlock)
		if err != nil {
			return nil, reject(CodeMalformedPayload, "decrypted block is invalid JSON", err)
		}
		if !equal {
			return nil, reject(CodeIntegrityFailure, "top-level encrypted block does not match JWE plaintext", nil)
		}
		cipherBlock = payload.DataToIntegrityProtectAndCipherBlock
	}

	document, err := decodeJSONValue(integrityBlock)
	if err != nil {
		return nil, reject(CodeMalformedPayload, "integrity-protect block is invalid JSON", err)
	}
	if _, ok := document.(map[string]any); !ok {
		return nil, reject(CodeMalformedPayload, "integrity-protect block must be a JSON object", nil)
	}
	if err := validateEmbeddedContext(document, expectedContextID); err != nil {
		return nil, err
	}

	v.mu.Lock()
	defer v.mu.Unlock()

	pending := make(map[sequenceKey]map[uint64]struct{})
	verified := make([]VerifiedModification, 0, len(payload.ModificationsBlock))
	nextWindows := make(map[sequenceKey]*sequenceWindow)
	for index, entry := range payload.ModificationsBlock {
		modification, err := v.verifyModification(context, entry, expectedContextID, &document)
		if err != nil {
			return nil, err
		}
		key := sequenceKey{contextID: expectedContextID, ipxID: modification.IPXID}
		window, ok := nextWindows[key]
		if !ok {
			window, ok = v.windows[key]
			if !ok {
				window = newSequenceWindow(context.sequenceWindow)
			}
			nextWindows[key] = window
		}
		if err := window.check(modification.Sequence); err != nil {
			return nil, err
		}
		if pending[key] == nil {
			pending[key] = make(map[uint64]struct{})
		}
		if _, duplicate := pending[key][modification.Sequence]; duplicate {
			return nil, reject(CodeReplayDetected, fmt.Sprintf("modification[%d] duplicates a sequence in this message", index), nil)
		}
		pending[key][modification.Sequence] = struct{}{}
		verified = append(verified, *modification)
	}

	reconstructed, err := json.Marshal(document)
	if err != nil {
		return nil, reject(CodePatchFailure, "cannot serialize reconstructed data", err)
	}

	// All checks passed. Commit sequence state atomically so a rejected message
	// cannot consume a sequence number and cause a false replay for the sender.
	for key, window := range nextWindows {
		v.windows[key] = window
	}
	for key, sequences := range pending {
		window := nextWindows[key]
		for sequence := range sequences {
			window.accept(sequence)
		}
	}

	return &VerifiedMessage{
		SecurityContextID: expectedContextID,
		IntegrityBlock:    append(json.RawMessage(nil), integrityBlock...),
		CipherBlock:       append(json.RawMessage(nil), cipherBlock...),
		Reconstructed:     json.RawMessage(reconstructed),
		Modifications:     verified,
	}, nil
}

func (v *Verifier) verifyModification(context *compiledContext, entry FlatJWS, expectedContextID string, document *any) (*VerifiedModification, error) {
	if entry.Protected == "" || entry.Payload == "" {
		return nil, reject(CodeMalformedPayload, "modification JWS is missing protected or payload", nil)
	}
	if entry.Signature == "" {
		return nil, reject(CodeUnsignedModification, "modification is not JWS-signed", nil)
	}
	if err := rejectNonEmptyUnprotected(entry.Header); err != nil {
		return nil, reject(CodeJWSHeaderInvalid, err.Error(), err)
	}

	headerJSON, err := decodeBase64URL("JWS protected header", entry.Protected)
	if err != nil {
		return nil, reject(CodeMalformedPayload, err.Error(), err)
	}
	header, err := parseJWSHeader(headerJSON)
	if err != nil {
		return nil, reject(CodeJWSHeaderInvalid, err.Error(), err)
	}
	if header.securityContextID != expectedContextID {
		return nil, reject(CodeContextMismatch, "modification JWS belongs to another security context", nil)
	}
	credential, ok := context.ipx[header.keyID]
	if !ok {
		return nil, reject(CodeUnknownIPXKey, "modification JWS kid is not negotiated", nil)
	}

	signature, err := decodeBase64URL("JWS signature", entry.Signature)
	if err != nil {
		return nil, reject(CodeMalformedPayload, err.Error(), err)
	}
	if _, err := verifyJWS(entry.Protected, entry.Payload, signature, expectedContextID, credential); err != nil {
		if ErrorCodeOf(err) != "" {
			return nil, err
		}
		return nil, reject(CodeSignatureInvalid, "JWS verification failed", err)
	}

	payloadBytes, err := decodeBase64URL("JWS payload", entry.Payload)
	if err != nil {
		return nil, reject(CodeMalformedPayload, err.Error(), err)
	}
	var operations []PatchOperation
	if err := unmarshalStrict(payloadBytes, &operations); err != nil {
		var unsupported *unsupportedPatchOperationError
		if errors.As(err, &unsupported) {
			return nil, reject(CodeUnsupportedOperation,
				fmt.Sprintf("operation %q is not supported", unsupported.op), err)
		}
		return nil, reject(CodeMalformedPayload, "JWS payload is not a JSON Patch array", err)
	}
	if len(operations) == 0 {
		return nil, reject(CodeMalformedPayload, "JWS payload contains no operations", nil)
	}
	if len(operations) > v.maxPatchesPerModification {
		return nil, reject(CodeTooManyPatchOperations, "patch count exceeds configured limit", nil)
	}

	for operationIndex, operation := range operations {
		tokens, err := parseJSONPointer(operation.Path)
		if err != nil {
			return nil, reject(CodeInvalidPointer, fmt.Sprintf("operation[%d]: %v", operationIndex, err), err)
		}
		if containsSensitiveToken(tokens) {
			return nil, reject(CodeSensitiveField, "operation touches a hard-protected field", nil)
		}
		if overlapsExplicitSensitive(tokens, context.sensitivePaths) {
			return nil, reject(CodeSensitiveField, "operation overlaps an application-specific protected pointer", nil)
		}
		if !credential.policy.allows(operation.Op, tokens) {
			return nil, reject(CodePolicyViolation, fmt.Sprintf("operation[%d] is not in the IPX allow-list", operationIndex), nil)
		}
		before, err := sensitiveSnapshot(*document, context.sensitivePaths)
		if err != nil {
			return nil, reject(CodePatchFailure, "cannot inspect protected fields", err)
		}
		for protectedPath := range before {
			protectedTokens, err := parseJSONPointer(protectedPath)
			if err != nil {
				return nil, reject(CodePatchFailure, "cannot inspect protected field path", err)
			}
			if pathsOverlap(tokens, protectedTokens) {
				return nil, reject(CodeSensitiveField, "operation overlaps a protected field currently in the document", nil)
			}
		}
		updated, err := applyOperation(*document, operation, tokens)
		if err != nil {
			return nil, reject(CodePatchFailure, fmt.Sprintf("operation[%d] failed: %v", operationIndex, err), err)
		}
		after, err := sensitiveSnapshot(updated, context.sensitivePaths)
		if err != nil {
			return nil, reject(CodePatchFailure, "cannot inspect protected fields after patch", err)
		}
		if !snapshotsEqual(before, after) {
			return nil, reject(CodeSensitiveField, "operation changed a protected field indirectly", nil)
		}
		*document = updated
	}

	return &VerifiedModification{
		IPXID:      credential.ipxID,
		KeyID:      credential.keyID,
		Sequence:   header.sequence,
		Operations: operations,
	}, nil
}

func overlapsExplicitSensitive(tokens []string, sensitivePaths [][]string) bool {
	for _, sensitive := range sensitivePaths {
		if pathsOverlap(tokens, sensitive) {
			return true
		}
	}
	return false
}

func validateEmbeddedContext(document any, expectedContextID string) error {
	for _, pointer := range []string{
		"/metaData/n32fContextId",
		"/metaData/securityContextId",
		"/n32fContextId",
		"/securityContextId",
	} {
		tokens, err := parseJSONPointer(pointer)
		if err != nil {
			return reject(CodeConfigurationInvalid, "invalid built-in metadata pointer", err)
		}
		value, ok := valueAtPath(document, tokens)
		if !ok {
			continue
		}
		contextID, ok := value.(string)
		if !ok || contextID == "" {
			return reject(CodeMalformedPayload, "embedded security context identifier is invalid", nil)
		}
		if contextID != expectedContextID {
			return reject(CodeContextMismatch, "embedded metadata belongs to another security context", nil)
		}
	}
	return nil
}

func newSequenceWindow(size uint64) *sequenceWindow {
	return &sequenceWindow{
		size: size,
		seen: make(map[uint64]struct{}),
	}
}

func (w *sequenceWindow) check(sequence uint64) error {
	if w.high == 0 {
		return nil
	}
	if sequence <= w.high {
		if w.high-sequence >= w.size {
			return reject(CodeSequenceOutOfWindow,
				fmt.Sprintf("sequence %d is outside the %d-message window", sequence, w.size), nil)
		}
		if _, replay := w.seen[sequence]; replay {
			return reject(CodeReplayDetected,
				fmt.Sprintf("sequence %d has already been accepted", sequence), nil)
		}
	}
	return nil
}

func (w *sequenceWindow) accept(sequence uint64) {
	if sequence > w.high {
		w.high = sequence
	}
	w.seen[sequence] = struct{}{}
	if w.high >= w.size {
		cutoff := w.high - w.size + 1
		for seenSequence := range w.seen {
			if seenSequence < cutoff {
				delete(w.seen, seenSequence)
			}
		}
	}
}
