package radius

import (
	"bytes"
	"crypto/hmac"
	"crypto/md5"
	"crypto/rand"
	"fmt"
)

const (
	// MaxUserPasswordLength is the RFC 2865 maximum plaintext password.
	MaxUserPasswordLength = 128
	blockSize             = 16
)

// GenerateAuthenticator returns 16 unpredictable octets for an
// Access-Request Request Authenticator.
func GenerateAuthenticator() ([16]byte, error) {
	var authenticator [16]byte
	if _, err := rand.Read(authenticator[:]); err != nil {
		return authenticator, fmt.Errorf("radius: generate authenticator: %w", err)
	}
	return authenticator, nil
}

func validateSecret(secret []byte) error {
	if len(secret) == 0 {
		return ErrEmptySecret
	}
	return nil
}

func validateRequestAuthenticator(requestAuthenticator []byte) error {
	if len(requestAuthenticator) != AuthenticatorSize {
		return fmt.Errorf("radius: Request Authenticator must be 16 bytes, got %d", len(requestAuthenticator))
	}
	return nil
}

func padUserPassword(password []byte) []byte {
	paddedLength := ((len(password) + blockSize - 1) / blockSize) * blockSize
	if paddedLength == 0 {
		// A transmitted User-Password value always contains at least one
		// complete encrypted block.
		paddedLength = blockSize
	}
	padded := make([]byte, paddedLength)
	copy(padded, password)
	return padded
}

// EncryptUserPassword implements RFC 2865 User-Password hiding for one or
// more 16-octet blocks.
//
//	K1 = MD5(secret + RequestAuthenticator)
//	Ci = Pi XOR Ki, where K(i>1) = MD5(secret + C(i-1))
//
// The password is NUL-padded to a multiple of 16 before encryption.
func EncryptUserPassword(password []byte, requestAuthenticator []byte, secret []byte) ([]byte, error) {
	if err := validateSecret(secret); err != nil {
		return nil, err
	}
	if err := validateRequestAuthenticator(requestAuthenticator); err != nil {
		return nil, err
	}
	if len(password) > MaxUserPasswordLength {
		return nil, fmt.Errorf("radius: User-Password plaintext length %d exceeds %d", len(password), MaxUserPasswordLength)
	}

	padded := padUserPassword(password)
	ciphertext := make([]byte, len(padded))
	previous := append([]byte(nil), requestAuthenticator...)

	for block := 0; block < len(padded); block += blockSize {
		digest := md5Hash(secret, previous)
		for offset := 0; offset < blockSize; offset++ {
			ciphertext[block+offset] = padded[block+offset] ^ digest[offset]
		}
		copy(previous, ciphertext[block:block+blockSize])
	}
	return ciphertext, nil
}

// DecryptUserPassword decrypts a User-Password attribute value and removes
// the trailing NUL padding added by EncryptUserPassword.
func DecryptUserPassword(ciphertext []byte, requestAuthenticator []byte, secret []byte) ([]byte, error) {
	padded, err := DecryptUserPasswordPadded(ciphertext, requestAuthenticator, secret)
	if err != nil {
		return nil, err
	}
	return bytes.TrimRight(padded, "\x00"), nil
}

// DecryptUserPasswordPadded decrypts and returns the complete padded
// plaintext blocks, including trailing NUL octets.
func DecryptUserPasswordPadded(ciphertext []byte, requestAuthenticator []byte, secret []byte) ([]byte, error) {
	if err := validateSecret(secret); err != nil {
		return nil, err
	}
	if err := validateRequestAuthenticator(requestAuthenticator); err != nil {
		return nil, err
	}
	if len(ciphertext) == 0 || len(ciphertext)%blockSize != 0 {
		return nil, fmt.Errorf("radius: User-Password ciphertext length %d must be a positive multiple of 16", len(ciphertext))
	}
	if len(ciphertext) > MaxUserPasswordLength {
		return nil, fmt.Errorf("radius: User-Password ciphertext length %d exceeds %d", len(ciphertext), MaxUserPasswordLength)
	}

	plaintext := make([]byte, len(ciphertext))
	previous := append([]byte(nil), requestAuthenticator...)
	for block := 0; block < len(ciphertext); block += blockSize {
		digest := md5Hash(secret, previous)
		for offset := 0; offset < blockSize; offset++ {
			plaintext[block+offset] = ciphertext[block+offset] ^ digest[offset]
		}
		copy(previous, ciphertext[block:block+blockSize])
	}
	return plaintext, nil
}

func md5Hash(secret, previous []byte) []byte {
	hash := md5.New()
	_, _ = hash.Write(secret)
	_, _ = hash.Write(previous)
	return hash.Sum(nil)
}

// SetUserPassword encrypts password with the packet's Request
// Authenticator and replaces any existing Type-2 attribute.
func (p *Packet) SetUserPassword(password, secret []byte) error {
	if p == nil {
		return ErrNilPacket
	}
	ciphertext, err := EncryptUserPassword(password, p.Authenticator[:], secret)
	if err != nil {
		return err
	}
	p.RemoveAttributes(AttrUserPassword)
	p.AddAttribute(Attribute{Type: AttrUserPassword, Value: ciphertext})
	return nil
}

// UserPassword finds Type 2 and decrypts it using the packet authenticator.
func (p *Packet) UserPassword(secret []byte) ([]byte, error) {
	if p == nil {
		return nil, ErrNilPacket
	}
	attribute, ok := p.GetAttribute(AttrUserPassword)
	if !ok {
		return nil, fmt.Errorf("radius: User-Password attribute (Type %d) not found", AttrUserPassword)
	}
	return DecryptUserPassword(attribute.Value, p.Authenticator[:], secret)
}

// UserPasswordPadded returns the decrypted password with padding intact.
func (p *Packet) UserPasswordPadded(secret []byte) ([]byte, error) {
	if p == nil {
		return nil, ErrNilPacket
	}
	attribute, ok := p.GetAttribute(AttrUserPassword)
	if !ok {
		return nil, fmt.Errorf("radius: User-Password attribute (Type %d) not found", AttrUserPassword)
	}
	return DecryptUserPasswordPadded(attribute.Value, p.Authenticator[:], secret)
}

// zeroedMessageAuthenticatorPacket returns a copy of the declared RADIUS
// packet with the unique Type-80 value replaced by sixteen zero octets.
func zeroedMessageAuthenticatorPacket(packet []byte) ([]byte, error) {
	if _, err := DecodePacket(packet); err != nil {
		return nil, err
	}
	message, err := declaredPacket(packet)
	if err != nil {
		return nil, err
	}
	normalized := append([]byte(nil), message...)

	offset := HeaderSize
	messageAuthenticatorCount := 0
	for offset < len(normalized) {
		attributeType := normalized[offset]
		attributeLength := int(normalized[offset+1])
		attributeEnd := offset + attributeLength
		if attributeType == AttrMessageAuthenticator {
			if attributeLength != 18 {
				return nil, fmt.Errorf("%w: Type-80 Length=%d, want 18", ErrMessageAuthenticator, attributeLength)
			}
			messageAuthenticatorCount++
			if messageAuthenticatorCount > 1 {
				return nil, fmt.Errorf("%w: multiple Type-80 attributes", ErrMessageAuthenticator)
			}
			for index := offset + 2; index < offset+18; index++ {
				normalized[index] = 0
			}
		}
		offset = attributeEnd
	}
	if messageAuthenticatorCount == 0 {
		return nil, fmt.Errorf("%w: Type-80 not found", ErrMessageAuthenticator)
	}
	return normalized, nil
}

// ComputeMessageAuthenticator calculates HMAC-MD5(secret, packet) after
// zeroing the Message-Authenticator value position. The input packet must
// already contain a well-formed Type-80 attribute.
func ComputeMessageAuthenticator(packet, secret []byte) ([16]byte, error) {
	if err := validateSecret(secret); err != nil {
		return [16]byte{}, err
	}
	normalized, err := zeroedMessageAuthenticatorPacket(packet)
	if err != nil {
		return [16]byte{}, err
	}
	mac := hmac.New(md5.New, secret)
	_, _ = mac.Write(normalized)
	var result [16]byte
	copy(result[:], mac.Sum(nil))
	return result, nil
}

// VerifyMessageAuthenticator verifies the RFC 2869 request form: HMAC-MD5
// over the complete packet with Type 80 zeroed. This is the correct form
// for Access-Request packets whose header Authenticator is already fixed.
func VerifyMessageAuthenticator(packet, secret []byte) error {
	packetStruct, err := DecodePacket(packet)
	if err != nil {
		return err
	}
	attributes := packetStruct.AttributesOf(AttrMessageAuthenticator)
	if len(attributes) != 1 || len(attributes[0].Value) != 16 {
		return fmt.Errorf("%w: need exactly one 16-octet Type-80 value", ErrMessageAuthenticator)
	}
	expected, err := ComputeMessageAuthenticator(packet, secret)
	if err != nil {
		return err
	}
	var received [16]byte
	copy(received[:], attributes[0].Value)
	if !hmac.Equal(expected[:], received[:]) {
		return fmt.Errorf("%w: HMAC-MD5 mismatch", ErrMessageAuthenticator)
	}
	return nil
}

// responseMessageAuthenticatorMessage builds the RFC 2869/RFC 3579 response
// HMAC input: Code, Identifier, Length, the Request Authenticator from the
// matching request, and Attributes with Type 80 zeroed.
func responseMessageAuthenticatorMessage(response []byte, requestAuthenticator [16]byte) ([]byte, error) {
	normalized, err := zeroedMessageAuthenticatorPacket(response)
	if err != nil {
		return nil, err
	}
	copy(normalized[4:HeaderSize], requestAuthenticator[:])
	return normalized, nil
}

// ComputeResponseMessageAuthenticator calculates the response form of
// Message-Authenticator using the matching request Authenticator in the
// header position and zeroing the Type-80 value.
func ComputeResponseMessageAuthenticator(response []byte, requestAuthenticator [16]byte, secret []byte) ([16]byte, error) {
	if err := validateSecret(secret); err != nil {
		return [16]byte{}, err
	}
	message, err := responseMessageAuthenticatorMessage(response, requestAuthenticator)
	if err != nil {
		return [16]byte{}, err
	}
	mac := hmac.New(md5.New, secret)
	_, _ = mac.Write(message)
	var result [16]byte
	copy(result[:], mac.Sum(nil))
	return result, nil
}

// VerifyResponseMessageAuthenticator verifies Type 80 in a response using
// the Request Authenticator from the corresponding request.
func VerifyResponseMessageAuthenticator(response []byte, requestAuthenticator [16]byte, secret []byte) error {
	packetStruct, err := DecodePacket(response)
	if err != nil {
		return err
	}
	attributes := packetStruct.AttributesOf(AttrMessageAuthenticator)
	if len(attributes) != 1 || len(attributes[0].Value) != 16 {
		return fmt.Errorf("%w: need exactly one 16-octet Type-80 value", ErrMessageAuthenticator)
	}
	expected, err := ComputeResponseMessageAuthenticator(response, requestAuthenticator, secret)
	if err != nil {
		return err
	}
	var received [16]byte
	copy(received[:], attributes[0].Value)
	if !hmac.Equal(expected[:], received[:]) {
		return fmt.Errorf("%w: response HMAC-MD5 mismatch", ErrMessageAuthenticator)
	}
	return nil
}

// ComputeResponseAuthenticator calculates
//
//	MD5(Code + Identifier + Length + RequestAuthenticator + Attributes + Secret)
//
// as defined by RFC 2865 and RFC 2866 for responses.
func ComputeResponseAuthenticator(response []byte, requestAuthenticator [16]byte, secret []byte) ([16]byte, error) {
	message, err := declaredPacket(response)
	if err != nil {
		return [16]byte{}, err
	}
	if _, err := DecodePacket(response); err != nil {
		return [16]byte{}, err
	}
	if err := validateSecret(secret); err != nil {
		return [16]byte{}, err
	}

	hash := md5.New()
	_, _ = hash.Write(message[0:4])
	_, _ = hash.Write(requestAuthenticator[:])
	_, _ = hash.Write(message[HeaderSize:])
	_, _ = hash.Write(secret)
	var result [16]byte
	copy(result[:], hash.Sum(nil))
	return result, nil
}

// VerifyResponseAuthenticator compares the response header Authenticator
// with the RFC 2865/2866 Response Authenticator.
func VerifyResponseAuthenticator(response []byte, requestAuthenticator [16]byte, secret []byte) error {
	packetStruct, err := DecodePacket(response)
	if err != nil {
		return err
	}
	expected, err := ComputeResponseAuthenticator(response, requestAuthenticator, secret)
	if err != nil {
		return err
	}
	if !hmac.Equal(expected[:], packetStruct.Authenticator[:]) {
		return fmt.Errorf("%w: MD5 mismatch", ErrResponseAuthenticator)
	}
	return nil
}

// VerifyResponse verifies both the Response Authenticator and the response
// Message-Authenticator.
func VerifyResponse(response []byte, request *Packet, secret []byte) error {
	if request == nil {
		return ErrNilPacket
	}
	if err := VerifyResponseAuthenticator(response, request.Authenticator, secret); err != nil {
		return err
	}
	if err := VerifyResponseMessageAuthenticator(response, request.Authenticator, secret); err != nil {
		return err
	}
	return nil
}

// ComputeAccountingRequestAuthenticator calculates the RFC 2866 accounting
// request authenticator over the packet with its 16-byte Authenticator
// position zeroed, followed by the shared secret.
func ComputeAccountingRequestAuthenticator(request []byte, secret []byte) ([16]byte, error) {
	message, err := declaredPacket(request)
	if err != nil {
		return [16]byte{}, err
	}
	if _, err := DecodePacket(request); err != nil {
		return [16]byte{}, err
	}
	if err := validateSecret(secret); err != nil {
		return [16]byte{}, err
	}

	zeroAuthenticator := make([]byte, HeaderSize-4)
	hash := md5.New()
	_, _ = hash.Write(message[0:4])
	_, _ = hash.Write(zeroAuthenticator)
	_, _ = hash.Write(message[HeaderSize:])
	_, _ = hash.Write(secret)
	var result [16]byte
	copy(result[:], hash.Sum(nil))
	return result, nil
}

// VerifyAccountingRequestAuthenticator verifies the RFC 2866 accounting
// Request Authenticator.
func VerifyAccountingRequestAuthenticator(request []byte, secret []byte) error {
	packetStruct, err := DecodePacket(request)
	if err != nil {
		return err
	}
	expected, err := ComputeAccountingRequestAuthenticator(request, secret)
	if err != nil {
		return err
	}
	if !hmac.Equal(expected[:], packetStruct.Authenticator[:]) {
		return fmt.Errorf("%w: MD5 mismatch", ErrAccountingAuthenticator)
	}
	return nil
}

// SignAccessRequest inserts and signs Type 80 over an Access-Request whose
// header Authenticator already contains the random Request Authenticator.
func SignAccessRequest(packet *Packet, secret []byte) ([]byte, error) {
	if packet == nil {
		return nil, ErrNilPacket
	}
	if err := validateSecret(secret); err != nil {
		return nil, err
	}
	packet.RemoveAttributes(AttrMessageAuthenticator)
	packet.AddAttribute(Attribute{Type: AttrMessageAuthenticator, Value: make([]byte, 16)})

	zeroPacket, err := EncodePacket(packet)
	if err != nil {
		return nil, err
	}
	mac, err := ComputeMessageAuthenticator(zeroPacket, secret)
	if err != nil {
		return nil, err
	}
	setMessageAuthenticator(packet, mac[:])
	return EncodePacket(packet)
}

// SignResponse signs a response with both Message-Authenticator and
// Response Authenticator, following the RFC 2869/RFC 3579 order:
// Type 80 is computed and inserted first using the Request Authenticator,
// then the Response Authenticator is computed over the final attributes.
func SignResponse(response, request *Packet, secret []byte) ([]byte, error) {
	if response == nil || request == nil {
		return nil, ErrNilPacket
	}
	if err := validateSecret(secret); err != nil {
		return nil, err
	}

	response.Identifier = request.Identifier
	response.RemoveAttributes(AttrMessageAuthenticator)
	response.AddAttribute(Attribute{Type: AttrMessageAuthenticator, Value: make([]byte, 16)})
	response.Authenticator = [16]byte{}

	zeroPacket, err := EncodePacket(response)
	if err != nil {
		return nil, err
	}
	mac, err := ComputeResponseMessageAuthenticator(zeroPacket, request.Authenticator, secret)
	if err != nil {
		return nil, err
	}
	setMessageAuthenticator(response, mac[:])

	messageAuthenticatedPacket, err := EncodePacket(response)
	if err != nil {
		return nil, err
	}
	responseAuth, err := ComputeResponseAuthenticator(messageAuthenticatedPacket, request.Authenticator, secret)
	if err != nil {
		return nil, err
	}
	response.Authenticator = responseAuth
	return EncodePacket(response)
}

// SignResponseAuthenticator computes only the RFC 2865 Response
// Authenticator and leaves any existing attributes unchanged.
func SignResponseAuthenticator(response, request *Packet, secret []byte) ([]byte, error) {
	if response == nil || request == nil {
		return nil, ErrNilPacket
	}
	if err := validateSecret(secret); err != nil {
		return nil, err
	}
	response.Identifier = request.Identifier
	response.Authenticator = [16]byte{}
	raw, err := EncodePacket(response)
	if err != nil {
		return nil, err
	}
	authenticator, err := ComputeResponseAuthenticator(raw, request.Authenticator, secret)
	if err != nil {
		return nil, err
	}
	response.Authenticator = authenticator
	return EncodePacket(response)
}

// SignAccountingRequest computes and inserts the RFC 2866 accounting
// Request Authenticator.
func SignAccountingRequest(packet *Packet, secret []byte) ([]byte, error) {
	if packet == nil {
		return nil, ErrNilPacket
	}
	if err := validateSecret(secret); err != nil {
		return nil, err
	}
	packet.Authenticator = [16]byte{}
	raw, err := EncodePacket(packet)
	if err != nil {
		return nil, err
	}
	authenticator, err := ComputeAccountingRequestAuthenticator(raw, secret)
	if err != nil {
		return nil, err
	}
	packet.Authenticator = authenticator
	return EncodePacket(packet)
}

func setMessageAuthenticator(packet *Packet, value []byte) {
	for index := len(packet.Attributes) - 1; index >= 0; index-- {
		if packet.Attributes[index].Type == AttrMessageAuthenticator {
			packet.Attributes[index].Value = append([]byte(nil), value...)
			return
		}
	}
	packet.AddAttribute(Attribute{Type: AttrMessageAuthenticator, Value: append([]byte(nil), value...)})
}
