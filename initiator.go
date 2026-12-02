package edhoc

import (
	"bytes"
	"crypto/ecdh"
	"crypto/rand"
	"fmt"
	"io"
)

// State is an EDHOC state-machine state.
type State uint8

const (
	StateInitial State = iota
	StateMessage1Sent
	StateMessage2Sent
	StateMessage3Sent
	StateMessage4Verified
	StateNegotiationRequired
	StateFailed
)

func (s State) String() string {
	switch s {
	case StateInitial:
		return "initial"
	case StateMessage1Sent:
		return "message_1_sent"
	case StateMessage2Sent:
		return "message_2_sent"
	case StateMessage3Sent:
		return "message_3_sent"
	case StateMessage4Verified:
		return "verified"
	case StateNegotiationRequired:
		return "negotiation_required"
	case StateFailed:
		return "failed"
	default:
		return "unknown"
	}
}

// InitiatorConfig configures the EDHOC Initiator.
type InitiatorConfig struct {
	Policy *SuitePolicy
	Store  *CredentialStore

	// OwnCredentialID is the canonical ID_CRED map of the Initiator's local
	// credential in Store.
	OwnCredentialID []byte

	// CI defaults to a fresh small integer when unset.
	CI ConnectionID
	// Method defaults to 0 when zero-valued, which is the normal SIG/SIG method.
	Method int
	// OfferedSuites is encoded verbatim in SUITES_I. The last element is the
	// selected suite. If empty, the policy's most preferred suite is used.
	OfferedSuites []int

	EAD1 []EADItem
	EAD3 []EADItem

	// Audit, when provided, is updated in place. Audit() returns a deep copy.
	Audit  *TranscriptAudit
	Random io.Reader
}

// Initiator is a single-use EDHOC state machine.
type Initiator struct {
	policy   *SuitePolicy
	store    *CredentialStore
	own      Credential
	ownID    []byte
	ci       ConnectionID
	method   int
	offered  []int
	selected int
	ead1     []EADItem
	ead3     []EADItem
	audit    *TranscriptAudit
	rng      io.Reader
	state    State

	suite             *CryptoSuite
	ephemeral         *ecdh.PrivateKey
	message1          []byte
	message2          []byte
	message3          []byte
	message4          []byte
	gy                []byte
	cr                ConnectionID
	prk2e             []byte
	prk3e2m           []byte
	prk4e3m           []byte
	k3                []byte
	iv3               []byte
	k4                []byte
	iv4               []byte
	prkOut            []byte
	prkExporter       []byte
	th2               []byte
	th3               []byte
	th4               []byte
	plaintext2        []byte
	plaintext3        []byte
	plaintext4        []byte
	peerCredential    Credential
	negotiationRounds int
}

// NewInitiator validates the configuration and constructs an Initiator.
func NewInitiator(cfg InitiatorConfig) (*Initiator, error) {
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
		return nil, fmt.Errorf("edhoc: initiator local credential: %w", err)
	}
	if !policy.SupportsMethod(cfg.Method) {
		return nil, protocolError(EDHOCErrorUnspecified, ErrUnsupportedMethod, "method %d is disabled by policy", cfg.Method)
	}
	offered := append([]int(nil), cfg.OfferedSuites...)
	if len(offered) == 0 {
		for _, id := range policy.PreferredSuites {
			offered = append(offered, id)
			break
		}
		if len(offered) == 0 {
			offered = append(offered, policy.AllowedSuites[0])
		}
	}
	seenOffered := make(map[int]struct{}, len(offered))
	for _, id := range offered {
		if !policy.SupportsSuite(id) {
			return nil, fmt.Errorf("%w: offered suite %d is disabled by policy", ErrSuiteDowngrade, id)
		}
		if _, ok := seenOffered[id]; ok {
			return nil, fmt.Errorf("%w: duplicate offered suite %d", ErrUnsupportedSuite, id)
		}
		seenOffered[id] = struct{}{}
	}
	ci := cfg.CI
	if !ci.IsSet() {
		ci, err = randomConnectionID(cfg.Random, ConnectionID{})
		if err != nil {
			return nil, err
		}
	}
	if err := validateConnectionID(ci); err != nil {
		return nil, err
	}
	audit := cfg.Audit
	if audit == nil {
		audit = &TranscriptAudit{}
	}
	audit.resetRound()
	audit.Method = cfg.Method
	audit.SuitesI = append([]int(nil), offered...)
	return &Initiator{
		policy: policy, store: cfg.Store, own: own,
		ownID: append([]byte(nil), cfg.OwnCredentialID...),
		ci:    ci, method: cfg.Method, offered: offered,
		selected: offered[len(offered)-1],
		ead1:     append([]EADItem(nil), cfg.EAD1...),
		ead3:     append([]EADItem(nil), cfg.EAD3...),
		audit:    audit, rng: cfg.Random, state: StateInitial,
	}, nil
}

// State returns the current state.
func (i *Initiator) State() State {
	if i == nil {
		return StateFailed
	}
	return i.state
}

// Audit returns a deep copy of the transcript audit.
func (i *Initiator) Audit() TranscriptAudit {
	if i == nil || i.audit == nil {
		return TranscriptAudit{}
	}
	return i.audit.Clone()
}

// SelectedSuite returns the currently selected suite ID.
func (i *Initiator) SelectedSuite() int {
	if i == nil {
		return 0
	}
	return i.selected
}

// Message1 generates and returns message_1. It is also called after HandleError
// to restart with a negotiated suite.
func (i *Initiator) Message1() ([]byte, error) {
	if i == nil {
		return nil, fmt.Errorf("%w: nil initiator", ErrState)
	}
	if i.state != StateInitial && i.state != StateNegotiationRequired {
		return nil, fmt.Errorf("%w: message_1 requires initial state (current %s)", ErrState, i.state)
	}
	suite, err := i.policy.suite(i.selected)
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	if err := validateLocalAuthentication(i.method, "initiator", suite, i.own, i.rng); err != nil {
		i.state = StateFailed
		return nil, err
	}
	ephemeral, err := suite.Curve.GenerateKey(i.rngOrDefault())
	if err != nil {
		i.state = StateFailed
		return nil, fmt.Errorf("edhoc: generate ephemeral key: %w", err)
	}
	gx := ephemeral.PublicKey().Bytes()
	message1, err := BuildMessage1(i.method, i.offered, gx, i.ci, i.ead1)
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	i.suite = suite
	i.ephemeral = ephemeral
	i.message1 = append([]byte(nil), message1...)
	i.audit.resetRound()
	i.audit.Method = i.method
	i.audit.SelectedSuite = i.selected
	i.audit.SuitesI = append([]int(nil), i.offered...)
	i.audit.Message1 = append([]byte(nil), message1...)
	i.audit.GX = append([]byte(nil), gx...)
	i.audit.CI = i.ci
	i.audit.HMessage1 = suiteHash(suite, message1)
	i.audit.NegotiationRounds = i.negotiationRounds
	i.state = StateMessage1Sent
	return append([]byte(nil), message1...), nil
}

// HandleError parses a responder Error Message. A wrong-suite error is accepted
// only if SUITES_R contains a suite that is both allowed by policy and was
// included verbatim in the original SUITES_I offer.
func (i *Initiator) HandleError(data []byte) error {
	if i == nil {
		return fmt.Errorf("%w: nil initiator", ErrState)
	}
	if i.state != StateMessage1Sent {
		return fmt.Errorf("%w: error message requires message_1_sent state", ErrState)
	}
	if err := i.policy.checkMessageSize(data); err != nil {
		return err
	}
	errMsg, err := ParseErrorMessage(data)
	if err != nil {
		return err
	}
	if errMsg.Code != EDHOCErrorWrongSuite {
		i.state = StateFailed
		return &ProtocolError{Code: errMsg.Code, Info: errMsg.Text, Err: ErrUnsupportedSuite}
	}
	if i.negotiationRounds > 0 {
		i.state = StateFailed
		return fmt.Errorf("%w: a second unauthenticated suite negotiation is not allowed", ErrSuiteDowngrade)
	}
	if len(errMsg.SuitesR) == 0 {
		i.state = StateFailed
		return fmt.Errorf("%w: empty SUITES_R", ErrSuiteDowngrade)
	}
	offered := make(map[int]struct{}, len(i.offered))
	for _, id := range i.offered {
		offered[id] = struct{}{}
	}
	var intersection []int
	for _, id := range i.offered {
		if !i.policy.SupportsSuite(id) {
			i.state = StateFailed
			return fmt.Errorf("%w: SUITES_R references policy-disabled suite %d", ErrSuiteDowngrade, id)
		}
	}
	for _, id := range errMsg.SuitesR {
		if _, wasOffered := offered[id]; !wasOffered {
			i.state = StateFailed
			return fmt.Errorf("%w: SUITES_R adds unoffered suite %d", ErrSuiteDowngrade, id)
		}
		if !i.policy.SupportsSuite(id) {
			i.state = StateFailed
			return fmt.Errorf("%w: SUITES_R references policy-disabled suite %d", ErrSuiteDowngrade, id)
		}
	}
	for _, id := range i.offered {
		for _, supported := range errMsg.SuitesR {
			if id == supported {
				// The previous selected suite is not a valid fallback target.
				if id != i.selected {
					intersection = append(intersection, id)
				}
				break
			}
		}
	}
	if len(intersection) == 0 {
		i.state = StateFailed
		return fmt.Errorf("%w: no mutually supported suite remains", ErrSuiteDowngrade)
	}
	chosen := intersection[0]
	retrySuites := make([]int, 0, len(intersection))
	for _, id := range intersection {
		if id != chosen {
			retrySuites = append(retrySuites, id)
		}
	}
	retrySuites = append(retrySuites, chosen)
	i.offered = retrySuites
	i.selected = chosen
	i.negotiationRounds++
	i.audit.NegotiationRounds = i.negotiationRounds
	i.audit.SelectedSuite = chosen
	i.audit.SuitesI = append([]int(nil), retrySuites...)
	i.state = StateNegotiationRequired
	return nil
}

// HandleMessage2 verifies message_2 and returns message_3.
func (i *Initiator) HandleMessage2(data []byte) ([]byte, error) {
	if i == nil {
		return nil, fmt.Errorf("%w: nil initiator", ErrState)
	}
	if i.state != StateMessage1Sent {
		return nil, fmt.Errorf("%w: message_2 requires message_1_sent state (current %s)", ErrState, i.state)
	}
	if err := i.policy.checkMessageSize(data); err != nil {
		return nil, err
	}
	peerLen := 0
	if i.suite != nil && i.suite.Curve != nil {
		peerLen = i.suite.PublicKeySize
	}
	msg2, err := ParseMessage2(data, peerLen)
	if err != nil {
		return nil, err
	}
	i.message2 = append([]byte(nil), data...)
	i.gy = append([]byte(nil), msg2.GY...)
	i.audit.Message2 = append([]byte(nil), data...)
	i.audit.GY = append([]byte(nil), msg2.GY...)

	gyPub, err := parseECDHPublic(i.suite, msg2.GY)
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	shared, err := ecdhShared(i.ephemeral, gyPub)
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	i.prk2e = hkdfExtract(i.suite.Hash, nil, shared)
	i.th2, err = ComputeTH2(i.suite, i.message1, msg2.GY)
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	i.audit.TH2 = append([]byte(nil), i.th2...)
	keystream, err := EDHOC_KDF(i.suite, i.prk2e, 0, i.th2, len(msg2.Ciphertext2))
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	i.plaintext2 = make([]byte, len(msg2.Ciphertext2))
	for n := range i.plaintext2 {
		i.plaintext2[n] = msg2.Ciphertext2[n] ^ keystream[n]
	}
	items, err := DecodeCBORSequence(i.plaintext2)
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	if len(items) < 3 {
		i.state = StateFailed
		return nil, fmt.Errorf("%w: PLAINTEXT_2 requires C_R, ID_CRED_R, Signature_or_MAC_2", ErrInvalidMessage)
	}
	cr, err := parseConnectionID(items[0])
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	if cr.Equal(i.ci) {
		i.state = StateFailed
		return nil, fmt.Errorf("%w: C_I and C_R are identical", ErrConnectionIDCollision)
	}
	i.cr = cr
	i.audit.CR = cr
	if items[1].Kind != CBORMap {
		i.state = StateFailed
		return nil, fmt.Errorf("%w: ID_CRED_R must be a map", ErrCredentialBinding)
	}
	idR := append([]byte(nil), items[1].Raw...)
	credR, err := i.store.Resolve(idR)
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	if !bytes.Equal(credR.IDCred, idR) {
		i.state = StateFailed
		return nil, fmt.Errorf("%w: ID_CRED_R/CRED_R mismatch", ErrCredentialBinding)
	}
	i.peerCredential = credR
	i.audit.IDCredR = idR
	i.audit.CREDR = append([]byte(nil), credR.CRED...)
	ead2, err := parseEADItems(items[3:])
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	if err := enforceCriticalEAD(ead2, i.policy); err != nil {
		i.state = StateFailed
		return nil, err
	}

	responderSignature, err := methodUsesSignature(i.method, "responder")
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	if responderSignature {
		i.prk3e2m = append([]byte(nil), i.prk2e...)
	} else {
		if credR.StaticPublicKey == nil {
			i.state = StateFailed
			return nil, fmt.Errorf("%w: responder credential has no static DH key", ErrAuthentication)
		}
		staticShared, err := ecdhShared(i.ephemeral, credR.StaticPublicKey)
		if err != nil {
			i.state = StateFailed
			return nil, err
		}
		i.prk3e2m = hkdfExtract(i.suite.Hash, i.prk2e, staticShared)
	}
	context2 := append(append(append(append(append([]byte(nil), cr.Encoded()...), idR...), encodeCBORLength(2, uint64(len(i.th2)))...), i.th2...), credR.CRED...)
	for _, item := range ead2 {
		context2 = append(context2, item.Raw...)
	}
	mac2Len := authMACLength(i.suite, responderSignature)
	i.audit.MAC2, err = deriveMAC(i.suite, i.prk3e2m, 2, context2, mac2Len)
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	if items[2].Kind != CBORBytes {
		i.state = StateFailed
		return nil, fmt.Errorf("%w: Signature_or_MAC_2 must be a byte string", ErrInvalidMessage)
	}
	sigOrMAC2 := append([]byte(nil), items[2].Bytes...)
	i.audit.Signature2 = append([]byte(nil), sigOrMAC2...)
	if responderSignature {
		external := append(append([]byte(nil), encodeCBORLength(2, uint64(len(i.th2)))...), i.th2...)
		external = append(external, credR.CRED...)
		for _, item := range ead2 {
			external = append(external, item.Raw...)
		}
		if err := verifyCredentialSignature(i.suite, credR, idR, external, i.audit.MAC2, sigOrMAC2); err != nil {
			i.state = StateFailed
			return nil, err
		}
	} else if err := verifyMAC(i.audit.MAC2, sigOrMAC2); err != nil {
		i.state = StateFailed
		return nil, err
	}

	i.th3, err = ComputeTH3(i.suite, i.th2, i.plaintext2, credR.CRED)
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	i.audit.TH3 = append([]byte(nil), i.th3...)
	i.audit.Plaintext2 = append([]byte(nil), i.plaintext2...)

	initiatorSignature, err := methodUsesSignature(i.method, "initiator")
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	if initiatorSignature {
		i.prk4e3m = append([]byte(nil), i.prk3e2m...)
	} else {
		if i.own.StaticPrivateKey == nil {
			i.state = StateFailed
			return nil, fmt.Errorf("%w: initiator credential has no static DH private key", ErrAuthentication)
		}
		staticShared, err := ecdhShared(i.own.StaticPrivateKey, gyPub)
		if err != nil {
			i.state = StateFailed
			return nil, err
		}
		salt4, err := EDHOC_KDF(i.suite, i.prk3e2m, 5, i.th3, i.suite.HashSize)
		if err != nil {
			i.state = StateFailed
			return nil, err
		}
		i.prk4e3m = hkdfExtract(i.suite.Hash, salt4, staticShared)
	}
	i.k3, err = EDHOC_KDF(i.suite, i.prk3e2m, 3, i.th3, i.suite.KeySize)
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	i.iv3, err = EDHOC_KDF(i.suite, i.prk3e2m, 4, i.th3, i.suite.NonceSize)
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	ead3 := append([]EADItem(nil), i.ead3...)
	if err := enforceCriticalEAD(ead3, i.policy); err != nil {
		i.state = StateFailed
		return nil, err
	}
	context3 := append(append(append(append([]byte(nil), i.ownID...), encodeCBORLength(2, uint64(len(i.th3)))...), i.th3...), i.own.CRED...)
	for _, item := range ead3 {
		context3 = append(context3, item.Raw...)
	}
	mac3Len := authMACLength(i.suite, initiatorSignature)
	i.audit.MAC3, err = deriveMAC(i.suite, i.prk4e3m, 6, context3, mac3Len)
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	if initiatorSignature {
		external := append(append([]byte(nil), encodeCBORLength(2, uint64(len(i.th3)))...), i.th3...)
		external = append(external, i.own.CRED...)
		for _, item := range ead3 {
			external = append(external, item.Raw...)
		}
		i.audit.Signature3, err = signCredential(i.rngOrDefault(), i.suite, i.own, i.ownID, external, i.audit.MAC3)
	} else {
		i.audit.Signature3 = append([]byte(nil), i.audit.MAC3...)
	}
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	i.plaintext3 = append([]byte(nil), i.ownID...)
	i.plaintext3 = append(i.plaintext3, encodeCBORLength(2, uint64(len(i.audit.Signature3)))...)
	i.plaintext3 = append(i.plaintext3, i.audit.Signature3...)
	for _, item := range ead3 {
		raw, err := encodeEADItem(item)
		if err != nil {
			i.state = StateFailed
			return nil, err
		}
		i.plaintext3 = append(i.plaintext3, raw...)
	}
	i.audit.Plaintext3 = append([]byte(nil), i.plaintext3...)
	i.audit.IDCredI = append([]byte(nil), i.ownID...)
	i.audit.CREDI = append([]byte(nil), i.own.CRED...)
	aead, err := i.suite.NewAEAD(i.k3)
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	ciphertext3 := aead.Seal(nil, i.iv3, i.plaintext3, append(encodeCBORLength(2, uint64(len(i.th3))), i.th3...))
	i.th4, err = ComputeTH4(i.suite, i.th3, i.plaintext3, i.own.CRED)
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	i.audit.TH4 = append([]byte(nil), i.th4...)
	message3, err := BuildMessage3(ciphertext3)
	if err != nil {
		i.state = StateFailed
		return nil, err
	}
	i.message3 = append([]byte(nil), message3...)
	i.audit.Message3 = append([]byte(nil), message3...)
	i.state = StateMessage3Sent
	return append([]byte(nil), message3...), nil
}

// HandleMessage4 verifies the optional fourth message and confirms PRK_out.
func (i *Initiator) HandleMessage4(data []byte) error {
	if i == nil {
		return fmt.Errorf("%w: nil initiator", ErrState)
	}
	if i.state != StateMessage3Sent {
		return fmt.Errorf("%w: message_4 requires message_3_sent state (current %s)", ErrState, i.state)
	}
	if err := i.policy.checkMessageSize(data); err != nil {
		return err
	}
	ciphertext4, err := ParseMessage4(data)
	if err != nil {
		i.state = StateFailed
		return err
	}
	i.message4 = append([]byte(nil), data...)
	i.audit.Message4 = append([]byte(nil), data...)
	i.k4, err = EDHOC_KDF(i.suite, i.prk4e3m, 8, i.th4, i.suite.KeySize)
	if err != nil {
		i.state = StateFailed
		return err
	}
	i.iv4, err = EDHOC_KDF(i.suite, i.prk4e3m, 9, i.th4, i.suite.NonceSize)
	if err != nil {
		i.state = StateFailed
		return err
	}
	aead, err := i.suite.NewAEAD(i.k4)
	if err != nil {
		i.state = StateFailed
		return err
	}
	aad := append(encodeCBORLength(2, uint64(len(i.th4))), i.th4...)
	i.plaintext4, err = aead.Open(nil, i.iv4, ciphertext4, aad)
	if err != nil {
		i.state = StateFailed
		return fmt.Errorf("%w: message_4 AEAD", ErrAuthentication)
	}
	i.audit.Plaintext4 = append([]byte(nil), i.plaintext4...)
	items, err := DecodeCBORSequence(i.plaintext4)
	if err != nil {
		i.state = StateFailed
		return err
	}
	ead4, err := parseEADItems(items)
	if err != nil {
		i.state = StateFailed
		return err
	}
	if err := enforceCriticalEAD(ead4, i.policy); err != nil {
		i.state = StateFailed
		return err
	}
	i.prkOut, err = EDHOC_KDF(i.suite, i.prk4e3m, 7, i.th4, i.suite.HashSize)
	if err != nil {
		i.state = StateFailed
		return err
	}
	i.prkExporter, err = EDHOC_KDF(i.suite, i.prkOut, 10, nil, i.suite.HashSize)
	if err != nil {
		i.state = StateFailed
		return err
	}
	i.audit.Verified = true
	i.state = StateMessage4Verified
	return nil
}

// PRKOut returns a copy of the final EDHOC session key material, only after
// message_4 has been verified.
func (i *Initiator) PRKOut() []byte {
	if i == nil || i.state != StateMessage4Verified {
		return nil
	}
	return append([]byte(nil), i.prkOut...)
}

// Export derives application keying material from the verified exporter key.
func (i *Initiator) Export(label int64, context []byte, length int) ([]byte, error) {
	if i == nil || i.state != StateMessage4Verified {
		return nil, fmt.Errorf("%w: exporter unavailable before message_4 verification", ErrState)
	}
	return EDHOC_KDF(i.suite, i.prkExporter, label, context, length)
}

func (i *Initiator) rngOrDefault() io.Reader {
	if i.rng != nil {
		return i.rng
	}
	return rand.Reader
}

func validateLocalAuthentication(method int, side string, suite *CryptoSuite, cred Credential, rng io.Reader) error {
	useSignature, err := methodUsesSignature(method, side)
	if err != nil {
		return err
	}
	if useSignature {
		testMAC := make([]byte, suite.HashSize)
		sig, err := signCredential(rng, suite, cred, cred.IDCred, []byte{0}, testMAC)
		if err != nil {
			return err
		}
		return verifyCredentialSignature(suite, cred, cred.IDCred, []byte{0}, testMAC, sig)
	}
	if cred.StaticPrivateKey == nil {
		return fmt.Errorf("%w: %s static DH private key is missing", ErrAuthentication, side)
	}
	if cred.StaticPublicKey == nil {
		return fmt.Errorf("%w: %s static DH public key is missing", ErrAuthentication, side)
	}
	if !cred.StaticPrivateKey.PublicKey().Equal(cred.StaticPublicKey) {
		return fmt.Errorf("%w: %s static DH public/private key mismatch", ErrAuthentication, side)
	}
	return nil
}
