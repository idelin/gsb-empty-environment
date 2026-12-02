package edhoc

import (
	"bytes"
	"crypto/ecdh"
	"crypto/rand"
	"fmt"
	"io"
)

// ResponderConfig configures the EDHOC Responder.
type ResponderConfig struct {
	Policy *SuitePolicy
	Store  *CredentialStore

	// OwnCredentialID is the canonical ID_CRED map of the Responder's local
	// credential in Store.
	OwnCredentialID []byte

	// CR defaults to a fresh small integer when unset.
	CR ConnectionID

	EAD2 []EADItem
	EAD4 []EADItem

	// SkipMessage4 permits a three-message protocol when the application
	// authenticates the responder by another channel. By default message_4 is
	// emitted for explicit key confirmation.
	SkipMessage4 bool

	Audit  *TranscriptAudit
	Random io.Reader
}

// Responder is a single-use EDHOC state machine.
type Responder struct {
	policy       *SuitePolicy
	store        *CredentialStore
	own          Credential
	ownID        []byte
	cr           ConnectionID
	ead2         []EADItem
	ead4         []EADItem
	skipMessage4 bool
	audit        *TranscriptAudit
	rng          io.Reader
	state        State
	lastError    *ErrorMessage

	suite          *CryptoSuite
	message1       *Message1
	message2       []byte
	message3       []byte
	message4       []byte
	ephemeral      *ecdh.PrivateKey
	gy             []byte
	prk2e          []byte
	prk3e2m        []byte
	prk4e3m        []byte
	k3             []byte
	iv3            []byte
	k4             []byte
	iv4            []byte
	th2            []byte
	th3            []byte
	th4            []byte
	plaintext2     []byte
	plaintext3     []byte
	plaintext4     []byte
	prkOut         []byte
	prkExporter    []byte
	peerCredential Credential
}

// NewResponder validates the configuration and constructs a Responder.
func NewResponder(cfg ResponderConfig) (*Responder, error) {
	policy, err := cfg.Policy.normalized()
	if err != nil {
		return nil, err
	}
	if cfg.Store == nil {
		return nil, fmt.Errorf("%w: nil credential store", ErrCredentialBinding)
	}
	if len(cfg.OwnCredentialID) == 0 {
		return nil, fmt.Errorf("%w: missing OwnCredentialID", ErrCredentialBinding)
	}
	own, err := cfg.Store.Resolve(cfg.OwnCredentialID)
	if err != nil {
		return nil, fmt.Errorf("edhoc: responder local credential: %w", err)
	}
	if err := validateConnectionID(cfg.CR); err != nil {
		return nil, err
	}
	audit := cfg.Audit
	if audit == nil {
		audit = &TranscriptAudit{}
	}
	audit.resetRound()
	return &Responder{
		policy: policy, store: cfg.Store, own: own,
		ownID: append([]byte(nil), cfg.OwnCredentialID...), cr: cfg.CR,
		ead2:         append([]EADItem(nil), cfg.EAD2...),
		ead4:         append([]EADItem(nil), cfg.EAD4...),
		skipMessage4: cfg.SkipMessage4,
		audit:        audit, rng: cfg.Random, state: StateInitial,
	}, nil
}

// State returns the current state.
func (r *Responder) State() State {
	if r == nil {
		return StateFailed
	}
	return r.state
}

// Audit returns a deep copy of the transcript audit.
func (r *Responder) Audit() TranscriptAudit {
	if r == nil || r.audit == nil {
		return TranscriptAudit{}
	}
	return r.audit.Clone()
}

// LastError returns the last protocol Error Message sent by HandleMessage1,
// or nil.
func (r *Responder) LastError() *ErrorMessage {
	if r == nil || r.lastError == nil {
		return nil
	}
	copy := *r.lastError
	copy.SuitesR = append([]int(nil), r.lastError.SuitesR...)
	copy.Raw = append([]byte(nil), r.lastError.Raw...)
	return &copy
}

// HandleMessage1 processes message_1. A wrong selected suite produces the
// standard EDHOC Error Message carrying SUITES_R and a nil Go error, because
// that response is part of normal negotiation and must be sent on the wire.
func (r *Responder) HandleMessage1(data []byte) ([]byte, error) {
	if r == nil {
		return nil, fmt.Errorf("%w: nil responder", ErrState)
	}
	if r.state != StateInitial {
		return nil, fmt.Errorf("%w: message_1 requires initial state (current %s)", ErrState, r.state)
	}
	if err := r.policy.checkMessageSize(data); err != nil {
		r.fail()
		return nil, err
	}
	msg1, err := ParseMessage1(data)
	if err != nil {
		r.fail()
		return nil, err
	}
	r.message1 = msg1
	r.audit.Message1 = append([]byte(nil), msg1.Raw...)
	r.audit.Method = msg1.Method
	r.audit.SuitesI = append([]int(nil), msg1.Suites...)
	r.audit.SelectedSuite = msg1.SelectedSuite
	r.audit.GX = append([]byte(nil), msg1.GX...)
	r.audit.CI = msg1.CI

	if err := enforceCriticalEAD(msg1.EAD, r.policy); err != nil {
		r.fail()
		return nil, err
	}
	if !r.policy.SupportsMethod(msg1.Method) {
		r.audit.NegotiationRounds++
		return r.sendError(EDHOCErrorUnspecified, "authentication method disabled by policy", nil)
	}
	if !r.policy.SupportsSuite(msg1.SelectedSuite) {
		supported := r.policy.NegotiateResponse(msg1.Suites)
		r.audit.NegotiationRounds++
		// A forged/invalid SUITES_R must never contain a policy-disabled suite.
		for _, id := range supported {
			if !r.policy.SupportsSuite(id) {
				r.fail()
				return nil, fmt.Errorf("%w: internal suite-policy inconsistency", ErrSuiteDowngrade)
			}
		}
		if len(supported) == 0 {
			return r.sendError(EDHOCErrorUnspecified, "no mutually supported cipher suite", nil)
		}
		// The selected suite is the final SUITES_I element, so it is excluded by
		// NegotiateResponse when unsupported.
		return r.sendError(EDHOCErrorWrongSuite, "", supported)
	}
	suite, err := r.policy.suite(msg1.SelectedSuite)
	if err != nil {
		r.fail()
		return nil, err
	}
	if msg1.SelectedSuite != msg1.Suites[len(msg1.Suites)-1] {
		r.fail()
		return nil, fmt.Errorf("%w: selected suite is not final SUITES_I element", ErrInvalidMessage)
	}
	if err := validateLocalAuthentication(msg1.Method, "responder", suite, r.own, r.rngOrDefault()); err != nil {
		r.fail()
		return nil, err
	}
	if msg1.CI.IsSet() && r.cr.IsSet() && msg1.CI.Equal(r.cr) {
		r.fail()
		return nil, fmt.Errorf("%w: configured C_R collides with C_I", ErrConnectionIDCollision)
	}
	if !r.cr.IsSet() {
		r.cr, err = randomConnectionID(r.rngOrDefault(), msg1.CI)
		if err != nil {
			r.fail()
			return nil, err
		}
	}
	if r.cr.Equal(msg1.CI) {
		r.fail()
		return nil, fmt.Errorf("%w: C_R equals C_I", ErrConnectionIDCollision)
	}
	gxPub, err := parseECDHPublic(suite, msg1.GX)
	if err != nil {
		r.fail()
		return nil, err
	}
	r.ephemeral, err = suite.Curve.GenerateKey(r.rngOrDefault())
	if err != nil {
		r.fail()
		return nil, fmt.Errorf("edhoc: generate responder ephemeral key: %w", err)
	}
	r.gy = r.ephemeral.PublicKey().Bytes()
	shared, err := ecdhShared(r.ephemeral, gxPub)
	if err != nil {
		r.fail()
		return nil, err
	}
	r.suite = suite
	r.prk2e = hkdfExtract(suite.Hash, nil, shared)
	r.th2, err = ComputeTH2(suite, msg1.Raw, r.gy)
	if err != nil {
		r.fail()
		return nil, err
	}
	r.audit.HMessage1 = suiteHash(suite, msg1.Raw)
	responderSignature, err := methodUsesSignature(msg1.Method, "responder")
	if err != nil {
		r.fail()
		return nil, err
	}
	if responderSignature {
		r.prk3e2m = append([]byte(nil), r.prk2e...)
	} else {
		if r.own.StaticPrivateKey == nil {
			r.fail()
			return nil, fmt.Errorf("%w: responder static DH private key missing", ErrAuthentication)
		}
		staticShared, err := ecdhShared(r.own.StaticPrivateKey, gxPub)
		if err != nil {
			r.fail()
			return nil, err
		}
		r.prk3e2m = hkdfExtract(suite.Hash, r.prk2e, staticShared)
	}
	ead2 := append([]EADItem(nil), r.ead2...)
	if err := enforceCriticalEAD(ead2, r.policy); err != nil {
		r.fail()
		return nil, err
	}
	context2 := append(append(append(append([]byte(nil), r.cr.Encoded()...), r.ownID...), encodeCBORLength(2, uint64(len(r.th2)))...), r.th2...)
	context2 = append(context2, r.own.CRED...)
	for _, item := range ead2 {
		raw, err := encodeEADItem(item)
		if err != nil {
			r.fail()
			return nil, err
		}
		context2 = append(context2, raw...)
	}
	mac2Len := authMACLength(suite, responderSignature)
	r.audit.MAC2, err = deriveMAC(suite, r.prk3e2m, 2, context2, mac2Len)
	if err != nil {
		r.fail()
		return nil, err
	}
	if responderSignature {
		external := append(append([]byte(nil), encodeCBORLength(2, uint64(len(r.th2)))...), r.th2...)
		external = append(external, r.own.CRED...)
		for _, item := range ead2 {
			raw, err := encodeEADItem(item)
			if err != nil {
				r.fail()
				return nil, err
			}
			external = append(external, raw...)
		}
		r.audit.Signature2, err = signCredential(r.rngOrDefault(), suite, r.own, r.ownID, external, r.audit.MAC2)
	} else {
		r.audit.Signature2 = append([]byte(nil), r.audit.MAC2...)
	}
	if err != nil {
		r.fail()
		return nil, err
	}
	r.plaintext2 = append([]byte(nil), r.cr.Encoded()...)
	r.plaintext2 = append(r.plaintext2, r.ownID...)
	r.plaintext2 = append(r.plaintext2, encodeCBORLength(2, uint64(len(r.audit.Signature2)))...)
	r.plaintext2 = append(r.plaintext2, r.audit.Signature2...)
	for _, item := range ead2 {
		raw, err := encodeEADItem(item)
		if err != nil {
			r.fail()
			return nil, err
		}
		r.plaintext2 = append(r.plaintext2, raw...)
	}
	keystream, err := EDHOC_KDF(suite, r.prk2e, 0, r.th2, len(r.plaintext2))
	if err != nil {
		r.fail()
		return nil, err
	}
	ciphertext2 := make([]byte, len(r.plaintext2))
	for n := range ciphertext2 {
		ciphertext2[n] = r.plaintext2[n] ^ keystream[n]
	}
	message2, err := BuildMessage2(r.gy, ciphertext2)
	if err != nil {
		r.fail()
		return nil, err
	}
	r.th3, err = ComputeTH3(suite, r.th2, r.plaintext2, r.own.CRED)
	if err != nil {
		r.fail()
		return nil, err
	}
	r.message2 = append([]byte(nil), message2...)
	r.audit.Message2 = append([]byte(nil), message2...)
	r.audit.GY = append([]byte(nil), r.gy...)
	r.audit.CR = r.cr
	r.audit.TH2 = append([]byte(nil), r.th2...)
	r.audit.TH3 = append([]byte(nil), r.th3...)
	r.audit.Plaintext2 = append([]byte(nil), r.plaintext2...)
	r.audit.IDCredR = append([]byte(nil), r.ownID...)
	r.audit.CREDR = append([]byte(nil), r.own.CRED...)
	r.state = StateMessage2Sent
	return append([]byte(nil), message2...), nil
}

// HandleMessage3 verifies message_3 and returns message_4 (or nil when
// SkipMessage4 is set).
func (r *Responder) HandleMessage3(data []byte) ([]byte, error) {
	if r == nil {
		return nil, fmt.Errorf("%w: nil responder", ErrState)
	}
	if r.state != StateMessage2Sent {
		return nil, fmt.Errorf("%w: message_3 requires message_2_sent state (current %s)", ErrState, r.state)
	}
	if err := r.policy.checkMessageSize(data); err != nil {
		r.fail()
		return nil, err
	}
	ciphertext3, err := ParseMessage3(data)
	if err != nil {
		r.fail()
		return nil, err
	}
	r.message3 = append([]byte(nil), data...)
	r.audit.Message3 = append([]byte(nil), data...)
	r.k3, err = EDHOC_KDF(r.suite, r.prk3e2m, 3, r.th3, r.suite.KeySize)
	if err != nil {
		r.fail()
		return nil, err
	}
	r.iv3, err = EDHOC_KDF(r.suite, r.prk3e2m, 4, r.th3, r.suite.NonceSize)
	if err != nil {
		r.fail()
		return nil, err
	}
	aead, err := r.suite.NewAEAD(r.k3)
	if err != nil {
		r.fail()
		return nil, err
	}
	aad := append(encodeCBORLength(2, uint64(len(r.th3))), r.th3...)
	r.plaintext3, err = aead.Open(nil, r.iv3, ciphertext3, aad)
	if err != nil {
		r.fail()
		return nil, fmt.Errorf("%w: message_3 AEAD", ErrAuthentication)
	}
	items, err := DecodeCBORSequence(r.plaintext3)
	if err != nil {
		r.fail()
		return nil, err
	}
	if len(items) < 2 {
		r.fail()
		return nil, fmt.Errorf("%w: PLAINTEXT_3 requires ID_CRED_I and Signature_or_MAC_3", ErrInvalidMessage)
	}
	if items[0].Kind != CBORMap {
		r.fail()
		return nil, fmt.Errorf("%w: ID_CRED_I must be a map", ErrCredentialBinding)
	}
	idI := append([]byte(nil), items[0].Raw...)
	credI, err := r.store.Resolve(idI)
	if err != nil {
		r.fail()
		return nil, err
	}
	if !bytes.Equal(credI.IDCred, idI) {
		r.fail()
		return nil, fmt.Errorf("%w: ID_CRED_I/CRED_I mismatch", ErrCredentialBinding)
	}
	if items[1].Kind != CBORBytes {
		r.fail()
		return nil, fmt.Errorf("%w: Signature_or_MAC_3 must be a byte string", ErrInvalidMessage)
	}
	sigOrMAC3 := append([]byte(nil), items[1].Bytes...)
	ead3, err := parseEADItems(items[2:])
	if err != nil {
		r.fail()
		return nil, err
	}
	if err := enforceCriticalEAD(ead3, r.policy); err != nil {
		r.fail()
		return nil, err
	}
	r.peerCredential = credI
	r.audit.IDCredI = append([]byte(nil), idI...)
	r.audit.CREDI = append([]byte(nil), credI.CRED...)
	r.audit.Plaintext3 = append([]byte(nil), r.plaintext3...)
	r.audit.Signature3 = append([]byte(nil), sigOrMAC3...)

	initiatorSignature, err := methodUsesSignature(r.message1.Method, "initiator")
	if err != nil {
		r.fail()
		return nil, err
	}
	if initiatorSignature {
		r.prk4e3m = append([]byte(nil), r.prk3e2m...)
	} else {
		if credI.StaticPublicKey == nil {
			r.fail()
			return nil, fmt.Errorf("%w: initiator credential has no static DH key", ErrAuthentication)
		}
		staticShared, err := ecdhShared(r.ephemeral, credI.StaticPublicKey)
		if err != nil {
			r.fail()
			return nil, err
		}
		salt4, err := EDHOC_KDF(r.suite, r.prk3e2m, 5, r.th3, r.suite.HashSize)
		if err != nil {
			r.fail()
			return nil, err
		}
		r.prk4e3m = hkdfExtract(r.suite.Hash, salt4, staticShared)
	}
	context3 := append(append(append([]byte(nil), idI...), encodeCBORLength(2, uint64(len(r.th3)))...), r.th3...)
	context3 = append(context3, credI.CRED...)
	for _, item := range ead3 {
		context3 = append(context3, item.Raw...)
	}
	mac3Len := authMACLength(r.suite, initiatorSignature)
	r.audit.MAC3, err = deriveMAC(r.suite, r.prk4e3m, 6, context3, mac3Len)
	if err != nil {
		r.fail()
		return nil, err
	}
	if initiatorSignature {
		external := append(append([]byte(nil), encodeCBORLength(2, uint64(len(r.th3)))...), r.th3...)
		external = append(external, credI.CRED...)
		for _, item := range ead3 {
			external = append(external, item.Raw...)
		}
		if err := verifyCredentialSignature(r.suite, credI, idI, external, r.audit.MAC3, sigOrMAC3); err != nil {
			r.fail()
			return nil, err
		}
	} else if err := verifyMAC(r.audit.MAC3, sigOrMAC3); err != nil {
		r.fail()
		return nil, err
	}
	r.th4, err = ComputeTH4(r.suite, r.th3, r.plaintext3, credI.CRED)
	if err != nil {
		r.fail()
		return nil, err
	}
	r.audit.TH3 = append([]byte(nil), r.th3...)
	r.audit.TH4 = append([]byte(nil), r.th4...)

	r.prkOut, err = EDHOC_KDF(r.suite, r.prk4e3m, 7, r.th4, r.suite.HashSize)
	if err != nil {
		r.fail()
		return nil, err
	}
	r.prkExporter, err = EDHOC_KDF(r.suite, r.prkOut, 10, nil, r.suite.HashSize)
	if err != nil {
		r.fail()
		return nil, err
	}
	if r.skipMessage4 {
		r.audit.Verified = true
		r.state = StateMessage4Verified
		return nil, nil
	}
	r.k4, err = EDHOC_KDF(r.suite, r.prk4e3m, 8, r.th4, r.suite.KeySize)
	if err != nil {
		r.fail()
		return nil, err
	}
	r.iv4, err = EDHOC_KDF(r.suite, r.prk4e3m, 9, r.th4, r.suite.NonceSize)
	if err != nil {
		r.fail()
		return nil, err
	}
	ead4 := append([]EADItem(nil), r.ead4...)
	if err := enforceCriticalEAD(ead4, r.policy); err != nil {
		r.fail()
		return nil, err
	}
	r.plaintext4 = nil
	for _, item := range ead4 {
		raw, err := encodeEADItem(item)
		if err != nil {
			r.fail()
			return nil, err
		}
		r.plaintext4 = append(r.plaintext4, raw...)
	}
	aead4, err := r.suite.NewAEAD(r.k4)
	if err != nil {
		r.fail()
		return nil, err
	}
	ciphertext4 := aead4.Seal(nil, r.iv4, r.plaintext4, append(encodeCBORLength(2, uint64(len(r.th4))), r.th4...))
	message4, err := BuildMessage4(ciphertext4)
	if err != nil {
		r.fail()
		return nil, err
	}
	r.message4 = append([]byte(nil), message4...)
	r.audit.Message4 = append([]byte(nil), message4...)
	r.audit.Plaintext4 = append([]byte(nil), r.plaintext4...)
	r.audit.Verified = true
	r.state = StateMessage4Verified
	return append([]byte(nil), message4...), nil
}

// PRKOut returns the final session key material after a verified handshake.
func (r *Responder) PRKOut() []byte {
	if r == nil || r.state != StateMessage4Verified {
		return nil
	}
	return append([]byte(nil), r.prkOut...)
}

// Export derives application keying material from the verified exporter key.
func (r *Responder) Export(label int64, context []byte, length int) ([]byte, error) {
	if r == nil || r.state != StateMessage4Verified {
		return nil, fmt.Errorf("%w: exporter unavailable before handshake verification", ErrState)
	}
	return EDHOC_KDF(r.suite, r.prkExporter, label, context, length)
}

func (r *Responder) sendError(code int, text string, suites []int) ([]byte, error) {
	msg := &ErrorMessage{Code: code, Text: text, SuitesR: append([]int(nil), suites...)}
	wire, err := msg.Marshal()
	if err != nil {
		r.fail()
		return nil, err
	}
	msg.Raw = append([]byte(nil), wire...)
	r.lastError = msg
	return wire, nil
}

func (r *Responder) fail() {
	r.state = StateFailed
	r.audit.Verified = false
}

func (r *Responder) rngOrDefault() io.Reader {
	if r.rng != nil {
		return r.rng
	}
	return rand.Reader
}
