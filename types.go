package prins

import (
	"crypto/ecdsa"
	"encoding/json"
	"fmt"
	"strings"
)

// JWSAlgorithm is a constrained JOSE signature algorithm. The package
// deliberately supports only the two algorithms used by the N32-f profile.
type JWSAlgorithm string

const (
	JWSHMACSHA256 JWSAlgorithm = "HS256"
	JWSECDSAP256  JWSAlgorithm = "ES256"
)

// PatchOp is a JSON Patch operation supported by the N32-f modification
// policy. move, copy and test are intentionally unsupported.
type PatchOp string

const (
	PatchAdd     PatchOp = "add"
	PatchReplace PatchOp = "replace"
	PatchRemove  PatchOp = "remove"
)

// PatchOperation is one RFC 6902 operation. Value is nil when the operation
// has no value member; a JSON null value is a non-nil RawMessage containing
// "null".
type PatchOperation struct {
	Op    PatchOp         `json:"op"`
	Path  string          `json:"path"`
	Value json.RawMessage `json:"value,omitempty"`
}

type rawPatchOperation struct {
	Op    string          `json:"op"`
	Path  string          `json:"path"`
	Value json.RawMessage `json:"value"`
}

type unsupportedPatchOperationError struct {
	op string
}

func (e *unsupportedPatchOperationError) Error() string {
	return fmt.Sprintf("unsupported operation %q", e.op)
}

// UnmarshalJSON validates operation shape and normalizes op to lower case.
func (p *PatchOperation) UnmarshalJSON(data []byte) error {
	var raw rawPatchOperation
	if err := unmarshalStrict(data, &raw); err != nil {
		return err
	}
	op := PatchOp(strings.ToLower(strings.TrimSpace(raw.Op)))
	switch op {
	case PatchAdd, PatchReplace:
		if len(raw.Value) == 0 {
			return fmt.Errorf("operation %q requires value", op)
		}
	case PatchRemove:
		if len(raw.Value) != 0 {
			return fmt.Errorf("operation %q must not contain value", op)
		}
	default:
		return &unsupportedPatchOperationError{op: raw.Op}
	}
	if strings.TrimSpace(raw.Path) == "" {
		return fmt.Errorf("path is required")
	}
	p.Op = op
	p.Path = raw.Path
	p.Value = raw.Value
	return nil
}

// FlatJWE is the flattened JSON JWE serialization used by reformattedData.
type FlatJWE struct {
	Protected    string          `json:"protected"`
	EncryptedKey string          `json:"encrypted_key,omitempty"`
	IV           string          `json:"iv"`
	Ciphertext   string          `json:"ciphertext"`
	Tag          string          `json:"tag"`
	AAD          string          `json:"aad"`
	Unprotected  json.RawMessage `json:"unprotected,omitempty"`
	Header       json.RawMessage `json:"header,omitempty"`
}

// FlatJWS is the flattened JSON JWS serialization used by
// modificationsBlock. Only the protected header is trusted.
type FlatJWS struct {
	Payload   string          `json:"payload"`
	Protected string          `json:"protected"`
	Signature string          `json:"signature"`
	Header    json.RawMessage `json:"header,omitempty"`
}

// ProtectedPayload is the N32-f envelope accepted by Verifier.Verify.
type ProtectedPayload struct {
	SecurityContextID string  `json:"securityContextId"`
	ReformattedData   FlatJWE `json:"reformattedData"`
	// The two blocks are optional outer mirrors. When omitted, the verifier
	// derives them from the authenticated JWE AAD and plaintext.
	DataToIntegrityProtectBlock          json.RawMessage `json:"dataToIntegrityProtectBlock,omitempty"`
	DataToIntegrityProtectAndCipherBlock json.RawMessage `json:"dataToIntegrityProtectAndCipherBlock,omitempty"`
	ModificationsBlock                   []FlatJWS       `json:"modificationsBlock,omitempty"`
}

// ProtectionPolicy is the negotiated N32-f application-protection profile.
// Empty fields select the secure defaults dir/A256GCM.
type ProtectionPolicy struct {
	KeyManagement     string `json:"keyManagement,omitempty"`
	ContentEncryption string `json:"contentEncryption,omitempty"`
}

// WhitelistEntry permits exact decoded JSON Pointer tokens for one IPX. There
// are no wildcard paths: one entry permits exactly one pointer.
type WhitelistEntry struct {
	Path       string    `json:"path"`
	Operations []PatchOp `json:"operations"`
}

// ModificationPolicy is the negotiated per-IPX allow-list. Anything not
// explicitly listed is denied.
type ModificationPolicy struct {
	Whitelist []WhitelistEntry `json:"whitelist"`
}

// IPXCredential binds one JWS key identifier to an intermediary identity and
// its modification policy.
type IPXCredential struct {
	// IPXID is optional when the map key already equals the intermediary ID.
	IPXID string `json:"ipxId,omitempty"`

	Algorithm JWSAlgorithm `json:"algorithm"`

	// HMACKey is used for HS256 and must contain at least 32 bytes.
	HMACKey []byte `json:"-"`

	// ECDSAPublicKey is used for ES256 and must be a P-256 key.
	ECDSAPublicKey *ecdsa.PublicKey `json:"-"`

	ModificationPolicy ModificationPolicy `json:"modificationPolicy"`
}

// ContextConfig contains the immutable state for one negotiated N32-f
// security context.
type ContextConfig struct {
	Protection ProtectionPolicy `json:"protection"`

	// SessionKey is the SEPP-to-SEPP content-encryption key established for
	// this security context.
	SessionKey []byte `json:"-"`

	// IPX maps a JWS kid to the intermediary's verification key and policy.
	IPX map[string]IPXCredential `json:"ipx"`

	// SequenceWindow is the number of recent sequence numbers retained per
	// (security context, IPX) channel. Zero selects the default of 64.
	SequenceWindow uint64 `json:"sequenceWindow,omitempty"`

	// SensitivePointers adds application-specific protected JSON Pointers.
	// Built-in SUPI/authentication-field deny rules cannot be disabled.
	SensitivePointers []string `json:"sensitivePointers,omitempty"`
}

// Config is immutable verifier configuration.
type Config struct {
	Contexts map[string]ContextConfig `json:"contexts"`

	// MaxPayloadBytes defaults to 1 MiB when zero.
	MaxPayloadBytes int `json:"maxPayloadBytes,omitempty"`

	// MaxModifications defaults to 64 when zero.
	MaxModifications int `json:"maxModifications,omitempty"`

	// MaxPatchesPerModification defaults to 128 when zero.
	MaxPatchesPerModification int `json:"maxPatchesPerModification,omitempty"`
}

// VerifiedModification reports an authenticated, policy-approved IPX patch.
type VerifiedModification struct {
	IPXID      string
	KeyID      string
	Sequence   uint64
	Operations []PatchOperation
}

// VerifiedMessage is returned only after all end-to-end and intermediary
// checks succeed. Reconstructed contains dataToIntegrityProtectBlock after the
// approved patches have been applied.
type VerifiedMessage struct {
	SecurityContextID string
	IntegrityBlock    json.RawMessage
	CipherBlock       json.RawMessage
	Reconstructed     json.RawMessage
	Modifications     []VerifiedModification
}
