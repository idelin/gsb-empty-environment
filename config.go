package prins

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"fmt"
	"math/big"
)

const (
	defaultSequenceWindow            = uint64(64)
	defaultMaxPayloadBytes           = 1 << 20
	defaultMaxModifications          = 64
	defaultMaxPatchesPerModification = 128
	absoluteMaxSequenceWindow        = uint64(1 << 20)
	minimumHMACKeyBytes              = 32
)

type compiledIPX struct {
	keyID     string
	ipxID     string
	algorithm JWSAlgorithm
	hmacKey   []byte
	publicKey *ecdsa.PublicKey
	policy    *compiledPolicy
}

type compiledContext struct {
	id             string
	protection     ProtectionPolicy
	sessionKey     []byte
	ipx            map[string]*compiledIPX
	sequenceWindow uint64
	sensitivePaths [][]string
}

func compileConfig(config Config) (map[string]*compiledContext, int, int, int, error) {
	if len(config.Contexts) == 0 {
		return nil, 0, 0, 0, reject(CodeConfigurationInvalid, "at least one security context is required", nil)
	}
	maxPayloadBytes := config.MaxPayloadBytes
	if maxPayloadBytes == 0 {
		maxPayloadBytes = defaultMaxPayloadBytes
	}
	if maxPayloadBytes < 4096 {
		return nil, 0, 0, 0, reject(CodeConfigurationInvalid, "max payload size is too small", nil)
	}
	maxModifications := config.MaxModifications
	if maxModifications == 0 {
		maxModifications = defaultMaxModifications
	}
	if maxModifications < 1 || maxModifications > 1024 {
		return nil, 0, 0, 0, reject(CodeConfigurationInvalid, "max modifications must be between 1 and 1024", nil)
	}
	maxPatches := config.MaxPatchesPerModification
	if maxPatches == 0 {
		maxPatches = defaultMaxPatchesPerModification
	}
	if maxPatches < 1 || maxPatches > 4096 {
		return nil, 0, 0, 0, reject(CodeConfigurationInvalid, "max patches per modification is out of range", nil)
	}

	contexts := make(map[string]*compiledContext, len(config.Contexts))
	for contextID, contextConfig := range config.Contexts {
		if contextID == "" {
			return nil, 0, 0, 0, reject(CodeConfigurationInvalid, "security context ID is empty", nil)
		}
		compiled, err := compileContext(contextID, contextConfig)
		if err != nil {
			return nil, 0, 0, 0, reject(CodeConfigurationInvalid, fmt.Sprintf("context %q: %v", contextID, err), err)
		}
		contexts[contextID] = compiled
	}
	return contexts, maxPayloadBytes, maxModifications, maxPatches, nil
}

func compileContext(contextID string, config ContextConfig) (*compiledContext, error) {
	protection, err := normalizeProtectionPolicy(config.Protection)
	if err != nil {
		return nil, err
	}
	keySize, err := contentKeySize(protection.ContentEncryption)
	if err != nil {
		return nil, err
	}
	if len(config.SessionKey) != keySize {
		return nil, fmt.Errorf("session key must be %d bytes for %s", keySize, protection.ContentEncryption)
	}

	window := config.SequenceWindow
	if window == 0 {
		window = defaultSequenceWindow
	}
	if window > absoluteMaxSequenceWindow {
		return nil, fmt.Errorf("sequence window exceeds %d", absoluteMaxSequenceWindow)
	}

	ipxCredentials := make(map[string]*compiledIPX, len(config.IPX))
	for keyID, credential := range config.IPX {
		if keyID == "" {
			return nil, fmt.Errorf("IPX key ID is empty")
		}
		compiled, err := compileIPXCredential(keyID, credential)
		if err != nil {
			return nil, fmt.Errorf("IPX key %q: %w", keyID, err)
		}
		ipxCredentials[keyID] = compiled
	}

	sensitivePaths := make([][]string, 0, len(config.SensitivePointers))
	for index, pointer := range config.SensitivePointers {
		tokens, err := parseJSONPointer(pointer)
		if err != nil {
			return nil, fmt.Errorf("sensitivePointers[%d]: %w", index, err)
		}
		sensitivePaths = append(sensitivePaths, tokens)
	}

	return &compiledContext{
		id:             contextID,
		protection:     protection,
		sessionKey:     cloneBytes(config.SessionKey),
		ipx:            ipxCredentials,
		sequenceWindow: window,
		sensitivePaths: sensitivePaths,
	}, nil
}

func normalizeProtectionPolicy(policy ProtectionPolicy) (ProtectionPolicy, error) {
	if policy.KeyManagement == "" {
		policy.KeyManagement = jweAlgorithmDirect
	}
	if policy.ContentEncryption == "" {
		policy.ContentEncryption = "A256GCM"
	}
	if policy.KeyManagement != jweAlgorithmDirect {
		return ProtectionPolicy{}, fmt.Errorf("unsupported key management algorithm %q", policy.KeyManagement)
	}
	if _, err := contentKeySize(policy.ContentEncryption); err != nil {
		return ProtectionPolicy{}, err
	}
	return policy, nil
}

func compileIPXCredential(keyID string, credential IPXCredential) (*compiledIPX, error) {
	ipxID := credential.IPXID
	if ipxID == "" {
		ipxID = keyID
	}
	policy, err := compilePolicy(credential.ModificationPolicy)
	if err != nil {
		return nil, fmt.Errorf("modification policy: %w", err)
	}

	compiled := &compiledIPX{
		keyID:     keyID,
		ipxID:     ipxID,
		algorithm: credential.Algorithm,
		policy:    policy,
	}
	switch credential.Algorithm {
	case JWSHMACSHA256:
		if len(credential.HMACKey) < minimumHMACKeyBytes {
			return nil, fmt.Errorf("HS256 key must be at least %d bytes", minimumHMACKeyBytes)
		}
		compiled.hmacKey = cloneBytes(credential.HMACKey)
	case JWSECDSAP256:
		if credential.ECDSAPublicKey == nil {
			return nil, fmt.Errorf("ES256 public key is required")
		}
		if credential.ECDSAPublicKey.Curve != elliptic.P256() {
			return nil, fmt.Errorf("ES256 public key must use P-256")
		}
		if credential.ECDSAPublicKey.X == nil || credential.ECDSAPublicKey.Y == nil ||
			!credential.ECDSAPublicKey.Curve.IsOnCurve(credential.ECDSAPublicKey.X, credential.ECDSAPublicKey.Y) {
			return nil, fmt.Errorf("ES256 public key is not on P-256")
		}
		x := new(big.Int).Set(credential.ECDSAPublicKey.X)
		y := new(big.Int).Set(credential.ECDSAPublicKey.Y)
		compiled.publicKey = &ecdsa.PublicKey{Curve: elliptic.P256(), X: x, Y: y}
	default:
		return nil, fmt.Errorf("unsupported IPX algorithm %q", credential.Algorithm)
	}
	return compiled, nil
}

func cloneBytes(input []byte) []byte {
	if input == nil {
		return nil
	}
	output := make([]byte, len(input))
	copy(output, input)
	return output
}
