package hip

import (
	"crypto/ecdsa"
	"crypto/hmac"
	"fmt"
	"io"
)

// FindIntegrityParameter returns the index and parameter for t.
func (p *Packet) FindIntegrityParameter(t ParameterType) (int, Parameter, error) {
	for i := range p.Parameters {
		if p.Parameters[i].Type == t {
			return i, p.Parameters[i], nil
		}
	}
	return -1, Parameter{}, fmt.Errorf("%w: %s", ErrMissingParameter, parameterName(t))
}

func parameterName(t ParameterType) string {
	switch t {
	case ParamHIPMAC:
		return "HIP_MAC"
	case ParamHIPMAC2:
		return "HIP_MAC_2"
	case ParamHIPSignature:
		return "HIP_SIGNATURE"
	case ParamHIPSignature2:
		return "HIP_SIGNATURE_2"
	case ParamHostID:
		return "HOST_ID"
	case ParamPuzzle:
		return "PUZZLE"
	case ParamSolution:
		return "SOLUTION"
	case ParamR1Counter:
		return "R1_COUNTER"
	case ParamDiffieHellman:
		return "DIFFIE_HELLMAN"
	case ParamSeq:
		return "SEQ"
	default:
		return fmt.Sprintf("parameter(%d)", t)
	}
}

// AddHIPMAC appends or replaces an HMAC parameter. The HMAC covers the
// packet prefix before targetType, with checksum zeroed and Header Length
// adjusted. extra is appended after that prefix (for HIP_MAC_2's HOST_ID
// binding).
func AddHIPMAC(p *Packet, targetType ParameterType, key, extra []byte) error {
	idx, _, err := p.FindIntegrityParameter(targetType)
	if err == nil {
		p.Parameters = append(p.Parameters[:idx], p.Parameters[idx+1:]...)
	}
	if !p.hasOnlyPrefixTypes(targetType) {
		return fmt.Errorf("%w: %s is not in its signed position", ErrParameterOrder, parameterName(targetType))
	}
	prefix, err := p.SigningBytes(len(p.Parameters))
	if err != nil {
		return err
	}
	prefix = append(prefix, extra...)
	digest := HMACSHA256(key, prefix)
	p.SetParameter(targetType, digest)
	return nil
}

func (p *Packet) hasOnlyPrefixTypes(targetType ParameterType) bool {
	for i := len(p.Parameters) - 1; i >= 0; i-- {
		if p.Parameters[i].Type >= targetType {
			return false
		}
	}
	return true
}

// VerifyHIPMAC verifies an HMAC parameter in constant time.
func VerifyHIPMAC(p *Packet, targetType ParameterType, key, extra []byte) error {
	idx, param, err := p.FindIntegrityParameter(targetType)
	if err != nil {
		return err
	}
	for i := 0; i < idx; i++ {
		if p.Parameters[i].Type >= targetType {
			return fmt.Errorf("%w: %s is out of order", ErrParameterOrder, parameterName(targetType))
		}
	}
	prefix, err := p.SigningBytes(idx)
	if err != nil {
		return err
	}
	prefix = append(prefix, extra...)
	want := HMACSHA256(key, prefix)
	if !hmac.Equal(param.Value, want) {
		return ErrBadHMAC
	}
	return nil
}

// SignPacket appends a HIP_SIGNATURE or HIP_SIGNATURE_2 parameter over
// every preceding parameter. The signature parameter must be last.
func SignPacket(p *Packet, sigType ParameterType, key *ecdsa.PrivateKey, rng io.Reader) error {
	idx, _, err := p.FindIntegrityParameter(sigType)
	if err == nil {
		p.Parameters = append(p.Parameters[:idx], p.Parameters[idx+1:]...)
	}
	if sigType != ParamHIPSignature && sigType != ParamHIPSignature2 {
		return fmt.Errorf("%w: unsupported signature type", ErrBadSignature)
	}
	prefix, err := signatureBytes(p, len(p.Parameters), sigType)
	if err != nil {
		return err
	}
	sig, err := SignECDSA(key, prefix, rng)
	if err != nil {
		return err
	}
	value, err := SignatureValue(sig)
	if err != nil {
		return err
	}
	p.SetParameter(sigType, value)
	if p.Parameters[len(p.Parameters)-1].Type != sigType {
		return fmt.Errorf("%w: signature is not the final parameter", ErrBadSignature)
	}
	return nil
}

// VerifyPacketSignature verifies a signature over all preceding parameters.
func VerifyPacketSignature(p *Packet, sigType ParameterType, pub *ecdsa.PublicKey) error {
	idx, param, err := p.FindIntegrityParameter(sigType)
	if err != nil {
		return err
	}
	if idx != len(p.Parameters)-1 {
		return fmt.Errorf("%w: signed parameter is not final", ErrBadSignature)
	}
	prefix, err := signatureBytes(p, idx, sigType)
	if err != nil {
		return err
	}
	sig, err := ParseSignatureValue(param.Value)
	if err != nil {
		return err
	}
	if !VerifyECDSA(pub, prefix, sig) {
		return ErrBadSignature
	}
	return nil
}

// signatureBytes implements RFC 7401 signature coverage. HIP_SIGNATURE_2
// is used in R1 and is calculated over a canonical copy with the
// Initiator (receiver) HIT and the PUZZLE Opaque and Random I fields
// temporarily zeroed. This lets a responder precompute and sign R1s
// before choosing per-initiator puzzle values. HIP_SIGNATURE covers the
// ordinary packet prefix.
func signatureBytes(p *Packet, limit int, sigType ParameterType) ([]byte, error) {
	if sigType != ParamHIPSignature2 {
		return p.SigningBytes(limit)
	}
	canonical := *p
	canonical.ReceiverHIT = HIT{}
	canonical.Parameters = make([]Parameter, limit)
	for i := 0; i < limit; i++ {
		canonical.Parameters[i] = NewParameter(p.Parameters[i].Type, p.Parameters[i].Value)
		if p.Parameters[i].Type == ParamPuzzle && len(canonical.Parameters[i].Value) >= 12 {
			value := canonical.Parameters[i].Value
			// PUZZLE: K(1), Lifetime(1), Opaque(2), Random I(8).
			for j := 2; j < 12 && j < len(value); j++ {
				value[j] = 0
			}
		}
	}
	return canonical.SigningBytes(limit)
}

// VerifyPacketEcdsaSignature is an alias for VerifyPacketSignature.
func VerifyPacketEcdsaSignature(p *Packet, sigType ParameterType, pub *ecdsa.PublicKey) error {
	return VerifyPacketSignature(p, sigType, pub)
}

// SignedPrefix returns the wire bytes covered by a signature/HMAC at
// parameter index limit. It is useful for auditing and tests.
func SignedPrefix(p *Packet, limit int) ([]byte, error) {
	return p.SigningBytes(limit)
}
