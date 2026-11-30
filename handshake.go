package tls13

import (
	"crypto/subtle"
	"fmt"
	"sync"
)

// Role identifies which side of a TLS connection a state machine represents.
type Role uint8

const (
	RoleClient Role = iota
	RoleServer
)

func (r Role) String() string {
	switch r {
	case RoleClient:
		return "client"
	case RoleServer:
		return "server"
	default:
		return fmt.Sprintf("Role(%d)", uint8(r))
	}
}

// HandshakeState is the externally visible phase of a handshake.
type HandshakeState uint8

const (
	StateStart HandshakeState = iota
	StateWaitServerHello
	StateHelloRetryReceived
	StateWaitClientHelloRetry
	StateServerHelloPending
	StateWaitEncryptedExtensions
	StateServerFlight
	StateWaitClientFinished
	StateComplete
)

func (s HandshakeState) String() string {
	switch s {
	case StateStart:
		return "start"
	case StateWaitServerHello:
		return "wait_server_hello"
	case StateHelloRetryReceived:
		return "hello_retry_received"
	case StateWaitClientHelloRetry:
		return "wait_client_hello_retry"
	case StateServerHelloPending:
		return "server_hello_pending"
	case StateWaitEncryptedExtensions:
		return "wait_encrypted_extensions"
	case StateServerFlight:
		return "server_flight"
	case StateWaitClientFinished:
		return "wait_client_finished"
	case StateComplete:
		return "complete"
	default:
		return fmt.Sprintf("HandshakeState(%d)", uint8(s))
	}
}

// Handshake is a TLS 1.3 handshake state machine and transcript manager. It
// validates role-specific message order, automatically folds ClientHello1 on
// HelloRetryRequest, derives handshake/application secrets from a supplied
// PSK and (EC)DHE shared secret, and verifies Finished verify_data.
//
// Handshake does not parse or authenticate certificates and does not perform
// key agreement; callers provide the (EC)DHE shared secret with SetSharedSecret.
type Handshake struct {
	mu sync.Mutex

	role       Role
	suite      CipherSuite
	ks         *KeySchedule
	transcript *TranscriptHash

	state HandshakeState

	sharedSecret   []byte
	verifyFinished bool

	hrrSent     bool
	hrrReceived bool

	serverHelloSeen bool
	eeSent          bool
	eeSeen          bool

	certificateRequestSent      bool
	certificateRequestSeen      bool
	clientAuthRequested         bool
	serverCertificateSent       bool
	serverCertificateSeen       bool
	serverCertificateVerifySent bool
	serverCertificateVerifySeen bool
	serverFinishedSent          bool
	serverFinishedSeen          bool
	clientCertificateSent       bool
	clientCertificateSeen       bool
	clientCertificateVerifySent bool
	clientCertificateVerifySeen bool
	clientFinishedSent          bool
	clientFinishedSeen          bool

	handshakeSecrets       TrafficSecrets
	applicationSecrets     TrafficSecrets
	haveHandshakeSecrets   bool
	haveApplicationSecrets bool

	exporterMasterSecret   []byte
	resumptionMasterSecret []byte
}

// NewHandshake creates a state machine with no PSK.
func NewHandshake(role Role, suite CipherSuite) (*Handshake, error) {
	if role != RoleClient && role != RoleServer {
		return nil, fmt.Errorf("%w: role %d", ErrIllegalParameter, role)
	}
	if !suite.Valid() {
		return nil, ErrInvalidCipherSuite
	}
	ks, err := NewKeySchedule(suite, nil)
	if err != nil {
		return nil, err
	}
	transcript, err := NewTranscriptHash(suite)
	if err != nil {
		return nil, err
	}
	return &Handshake{
		role:           role,
		suite:          suite,
		ks:             ks,
		transcript:     transcript,
		state:          StateStart,
		verifyFinished: true,
	}, nil
}

// NewClientHandshake creates a client-side state machine.
func NewClientHandshake(suite CipherSuite) (*Handshake, error) {
	return NewHandshake(RoleClient, suite)
}

// NewServerHandshake creates a server-side state machine.
func NewServerHandshake(suite CipherSuite) (*Handshake, error) {
	return NewHandshake(RoleServer, suite)
}

func (h *Handshake) Role() Role                { return h.role }
func (h *Handshake) Suite() CipherSuite        { return h.suite }
func (h *Handshake) KeySchedule() *KeySchedule { return h.ks }

func (h *Handshake) State() HandshakeState {
	h.mu.Lock()
	defer h.mu.Unlock()
	return h.state
}

func (h *Handshake) Complete() bool {
	return h.State() == StateComplete
}

// SetPSK installs a pre-shared key. It must be called before the first
// handshake message is processed. A nil PSK selects the RFC 8446 all-zero
// "no PSK" input.
func (h *Handshake) SetPSK(psk []byte) error {
	h.mu.Lock()
	defer h.mu.Unlock()
	if len(h.transcript.messages) != 0 || h.serverHelloSeen {
		return fmt.Errorf("%w: PSK must be set before the handshake begins", ErrHandshakeState)
	}
	ks, err := NewKeySchedule(h.suite, psk)
	if err != nil {
		return err
	}
	h.ks = ks
	return nil
}

// SetSharedSecret installs the (EC)DHE shared secret. It may be called before
// ServerHello or later; if ServerHello is already in the transcript, the
// handshake secret is derived immediately. An empty slice is valid for a
// PSK-only handshake.
func (h *Handshake) SetSharedSecret(sharedSecret []byte) error {
	h.mu.Lock()
	defer h.mu.Unlock()
	h.sharedSecret = cloneBytes(sharedSecret)
	if h.serverHelloSeen && !h.haveHandshakeSecrets {
		return h.deriveHandshakeSecretsLocked()
	}
	return nil
}

// SetVerifyFinished enables or disables Finished MAC checking. It is enabled
// by default. Disabling it is intended only for protocol-shape tests.
func (h *Handshake) SetVerifyFinished(verify bool) {
	h.mu.Lock()
	defer h.mu.Unlock()
	h.verifyFinished = verify
}

// TranscriptHash returns Transcript-Hash(messages).
func (h *Handshake) TranscriptHash() []byte {
	h.mu.Lock()
	defer h.mu.Unlock()
	return h.transcript.Hash()
}

// TranscriptClone returns an independent copy of the transcript manager.
func (h *Handshake) TranscriptClone() (*TranscriptHash, error) {
	h.mu.Lock()
	defer h.mu.Unlock()
	return h.transcript.Clone()
}

// WriteHandshake validates and appends an outgoing handshake message.
func (h *Handshake) WriteHandshake(raw []byte) error {
	h.mu.Lock()
	defer h.mu.Unlock()
	return h.writeHandshakeLocked(raw)
}

// ReadHandshake validates an incoming handshake message, verifies Finished
// when applicable, and appends it to the transcript.
func (h *Handshake) ReadHandshake(raw []byte) error {
	h.mu.Lock()
	defer h.mu.Unlock()
	return h.readHandshakeLocked(raw)
}

func (h *Handshake) writeHandshakeLocked(raw []byte) error {
	message, err := ParseHandshakeMessage(raw)
	if err != nil {
		return err
	}
	if h.state == StateComplete {
		return protocolError(AlertUnexpectedMessage, ErrUnexpectedHandshake,
			"%s message after handshake completion", message.Type)
	}
	switch h.role {
	case RoleClient:
		return h.writeClientHandshakeLocked(message)
	case RoleServer:
		return h.writeServerHandshakeLocked(message)
	default:
		return fmt.Errorf("%w: role %d", ErrIllegalParameter, h.role)
	}
}

func (h *Handshake) readHandshakeLocked(raw []byte) error {
	message, err := ParseHandshakeMessage(raw)
	if err != nil {
		return err
	}
	if h.state == StateComplete {
		return protocolError(AlertUnexpectedMessage, ErrUnexpectedHandshake,
			"%s message after handshake completion", message.Type)
	}
	switch h.role {
	case RoleClient:
		return h.readClientHandshakeLocked(message)
	case RoleServer:
		return h.readServerHandshakeLocked(message)
	default:
		return fmt.Errorf("%w: role %d", ErrIllegalParameter, h.role)
	}
}

func (h *Handshake) writeClientHandshakeLocked(message HandshakeMessage) error {
	switch message.Type {
	case HandshakeTypeClientHello:
		if h.state != StateStart && h.state != StateHelloRetryReceived {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.state = StateWaitServerHello
		return nil
	case HandshakeTypeCertificate:
		if h.state != StateWaitClientFinished || !h.clientAuthRequested || h.clientCertificateSent {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.clientCertificateSent = true
		return nil
	case HandshakeTypeCertificateVerify:
		if h.state != StateWaitClientFinished || !h.clientCertificateSent || h.clientCertificateVerifySent {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.clientCertificateVerifySent = true
		return nil
	case HandshakeTypeFinished:
		if h.state != StateWaitClientFinished {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if h.clientAuthRequested && (!h.clientCertificateSent || !h.clientCertificateVerifySent) {
			return protocolError(AlertUnexpectedMessage, ErrUnexpectedHandshake,
				"client Finished before requested certificate authentication")
		}
		if err := h.checkLocalFinishedLocked(message.Body); err != nil {
			return err
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.clientFinishedSent = true
		h.state = StateComplete
		return h.deriveResumptionLocked()
	default:
		return unexpectedHandshake(h.state, message.Type, h.role)
	}
}

func (h *Handshake) writeServerHandshakeLocked(message HandshakeMessage) error {
	switch message.Type {
	case HandshakeTypeHelloRetryRequest:
		if h.state != StateServerHelloPending || h.hrrSent {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.hrrSent = true
		h.state = StateWaitClientHelloRetry
		return nil
	case HandshakeTypeServerHello:
		if h.state != StateServerHelloPending {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.serverHelloSeen = true
		h.state = StateWaitEncryptedExtensions
		return h.deriveHandshakeSecretsLocked()
	case HandshakeTypeEncryptedExtensions:
		if h.state != StateWaitEncryptedExtensions || h.eeSent {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.eeSent = true
		h.state = StateServerFlight
		return nil
	case HandshakeTypeCertificateRequest:
		if h.state != StateServerFlight || h.certificateRequestSent || h.serverCertificateSent ||
			h.serverFinishedSent {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.certificateRequestSent = true
		h.clientAuthRequested = true
		return nil
	case HandshakeTypeCertificate:
		if h.state != StateServerFlight || h.serverCertificateSent || h.serverFinishedSent {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.serverCertificateSent = true
		return nil
	case HandshakeTypeCertificateVerify:
		if h.state != StateServerFlight || !h.serverCertificateSent || h.serverCertificateVerifySent {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.serverCertificateVerifySent = true
		return nil
	case HandshakeTypeFinished:
		if h.state != StateServerFlight {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if h.serverCertificateSent && !h.serverCertificateVerifySent {
			return protocolError(AlertUnexpectedMessage, ErrUnexpectedHandshake,
				"server Finished before CertificateVerify")
		}
		if err := h.checkLocalFinishedLocked(message.Body); err != nil {
			return err
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.serverFinishedSent = true
		h.state = StateWaitClientFinished
		return h.deriveApplicationSecretsLocked()
	default:
		return unexpectedHandshake(h.state, message.Type, h.role)
	}
}

func (h *Handshake) readClientHandshakeLocked(message HandshakeMessage) error {
	switch message.Type {
	case HandshakeTypeHelloRetryRequest:
		if h.state != StateWaitServerHello || h.hrrReceived {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.hrrReceived = true
		h.state = StateHelloRetryReceived
		return nil
	case HandshakeTypeServerHello:
		if h.state != StateWaitServerHello {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.serverHelloSeen = true
		h.state = StateWaitEncryptedExtensions
		return h.deriveHandshakeSecretsLocked()
	case HandshakeTypeEncryptedExtensions:
		if h.state != StateWaitEncryptedExtensions || h.eeSeen {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.eeSeen = true
		h.state = StateServerFlight
		return nil
	case HandshakeTypeCertificateRequest:
		if h.state != StateServerFlight || h.certificateRequestSeen || h.serverCertificateSeen ||
			h.serverFinishedSeen {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.certificateRequestSeen = true
		h.clientAuthRequested = true
		return nil
	case HandshakeTypeCertificate:
		if h.state != StateServerFlight || h.serverCertificateSeen || h.serverFinishedSeen {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.serverCertificateSeen = true
		return nil
	case HandshakeTypeCertificateVerify:
		if h.state != StateServerFlight || !h.serverCertificateSeen || h.serverCertificateVerifySeen {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.serverCertificateVerifySeen = true
		return nil
	case HandshakeTypeFinished:
		if h.state != StateServerFlight {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if h.serverCertificateSeen && !h.serverCertificateVerifySeen {
			return protocolError(AlertUnexpectedMessage, ErrUnexpectedHandshake,
				"server Finished before CertificateVerify")
		}
		if err := h.checkPeerFinishedLocked(message.Body); err != nil {
			return err
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.serverFinishedSeen = true
		h.state = StateWaitClientFinished
		return h.deriveApplicationSecretsLocked()
	default:
		return unexpectedHandshake(h.state, message.Type, h.role)
	}
}

func (h *Handshake) readServerHandshakeLocked(message HandshakeMessage) error {
	switch message.Type {
	case HandshakeTypeClientHello:
		if h.state != StateStart && h.state != StateWaitClientHelloRetry {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.state = StateServerHelloPending
		return nil
	case HandshakeTypeCertificate:
		if h.state != StateWaitClientFinished || !h.clientAuthRequested || h.clientCertificateSeen {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.clientCertificateSeen = true
		return nil
	case HandshakeTypeCertificateVerify:
		if h.state != StateWaitClientFinished || !h.clientCertificateSeen || h.clientCertificateVerifySeen {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.clientCertificateVerifySeen = true
		return nil
	case HandshakeTypeFinished:
		if h.state != StateWaitClientFinished {
			return unexpectedHandshake(h.state, message.Type, h.role)
		}
		if h.clientAuthRequested && (!h.clientCertificateSeen || !h.clientCertificateVerifySeen) {
			return protocolError(AlertUnexpectedMessage, ErrUnexpectedHandshake,
				"client Finished before requested certificate authentication")
		}
		if err := h.checkPeerFinishedLocked(message.Body); err != nil {
			return err
		}
		if err := h.transcript.AddHandshakeMessage(message.Raw); err != nil {
			return err
		}
		h.clientFinishedSeen = true
		h.state = StateComplete
		return h.deriveResumptionLocked()
	default:
		return unexpectedHandshake(h.state, message.Type, h.role)
	}
}

func unexpectedHandshake(state HandshakeState, messageType HandshakeType, role Role) error {
	return protocolError(AlertUnexpectedMessage, ErrUnexpectedHandshake,
		"%s received in state %s by %s", messageType, state, role)
}

func (h *Handshake) deriveHandshakeSecretsLocked() error {
	if h.haveHandshakeSecrets {
		return nil
	}
	if !h.serverHelloSeen {
		return fmt.Errorf("%w: ServerHello not in transcript", ErrKeyUnavailable)
	}
	shared := h.sharedSecret
	if shared == nil {
		shared = []byte{}
	}
	if _, err := h.ks.DeriveHandshakeSecret(shared); err != nil {
		return err
	}
	secrets, err := h.ks.DeriveHandshakeTrafficSecrets(h.transcript.Hash())
	if err != nil {
		return err
	}
	h.handshakeSecrets = secrets
	h.haveHandshakeSecrets = true
	return nil
}

func (h *Handshake) deriveApplicationSecretsLocked() error {
	if h.haveApplicationSecrets {
		return nil
	}
	if !h.haveHandshakeSecrets {
		return fmt.Errorf("%w: handshake traffic secrets not available", ErrKeyUnavailable)
	}
	transcriptHash := h.transcript.Hash()
	secrets, err := h.ks.DeriveApplicationTrafficSecrets(transcriptHash)
	if err != nil {
		return err
	}
	exporter, err := h.ks.DeriveExporterMasterSecret(transcriptHash)
	if err != nil {
		return err
	}
	h.applicationSecrets = secrets
	h.exporterMasterSecret = exporter
	h.haveApplicationSecrets = true
	return nil
}

func (h *Handshake) deriveResumptionLocked() error {
	if h.resumptionMasterSecret != nil {
		return nil
	}
	if !h.haveHandshakeSecrets {
		return fmt.Errorf("%w: handshake traffic secrets not available", ErrKeyUnavailable)
	}
	secret, err := h.ks.DeriveResumptionMasterSecret(h.transcript.Hash())
	if err != nil {
		return err
	}
	h.resumptionMasterSecret = secret
	return nil
}

func (h *Handshake) checkLocalFinishedLocked(body []byte) error {
	if len(body) != h.suite.HashSize() {
		return protocolError(AlertDecodeError, ErrFinishedVerification,
			"Finished is %d bytes, want %d", len(body), h.suite.HashSize())
	}
	if !h.verifyFinished {
		return nil
	}
	secret := h.localHandshakeSecretLocked()
	if len(secret) == 0 {
		return fmt.Errorf("%w: cannot verify local Finished", ErrKeyUnavailable)
	}
	expected, err := FinishedVerifyData(h.suite, secret, h.transcript.Hash())
	if err != nil {
		return err
	}
	if subtle.ConstantTimeCompare(expected, body) != 1 {
		return protocolError(AlertDecryptError, ErrFinishedVerification, "outgoing Finished verify_data mismatch")
	}
	return nil
}

func (h *Handshake) checkPeerFinishedLocked(body []byte) error {
	if len(body) != h.suite.HashSize() {
		return protocolError(AlertDecodeError, ErrFinishedVerification,
			"Finished is %d bytes, want %d", len(body), h.suite.HashSize())
	}
	if !h.verifyFinished {
		return nil
	}
	secret := h.peerHandshakeSecretLocked()
	if len(secret) == 0 {
		return fmt.Errorf("%w: cannot verify peer Finished", ErrKeyUnavailable)
	}
	if err := VerifyFinishedData(h.suite, secret, h.transcript.Hash(), body); err != nil {
		return protocolError(AlertDecryptError, err, "peer Finished verify_data mismatch")
	}
	return nil
}

func (h *Handshake) localHandshakeSecretLocked() []byte {
	if h.role == RoleClient {
		return h.handshakeSecrets.Client
	}
	return h.handshakeSecrets.Server
}

func (h *Handshake) peerHandshakeSecretLocked() []byte {
	if h.role == RoleClient {
		return h.handshakeSecrets.Server
	}
	return h.handshakeSecrets.Client
}

// BuildFinished computes verify_data over the current transcript, writes the
// Finished message into the transcript, and returns the complete message.
func (h *Handshake) BuildFinished() ([]byte, error) {
	h.mu.Lock()
	defer h.mu.Unlock()
	if !h.canWriteFinishedLocked() {
		return nil, unexpectedHandshake(h.state, HandshakeTypeFinished, h.role)
	}
	secret := h.localHandshakeSecretLocked()
	if len(secret) == 0 {
		return nil, fmt.Errorf("%w: handshake traffic secret not available", ErrKeyUnavailable)
	}
	verifyData, err := FinishedVerifyData(h.suite, secret, h.transcript.Hash())
	if err != nil {
		return nil, err
	}
	raw := MarshalHandshakeMessage(HandshakeTypeFinished, verifyData)
	if err := h.writeHandshakeLocked(raw); err != nil {
		return nil, err
	}
	return raw, nil
}

func (h *Handshake) canWriteFinishedLocked() bool {
	switch h.role {
	case RoleClient:
		if h.state != StateWaitClientFinished {
			return false
		}
		return !h.clientAuthRequested || (h.clientCertificateSent && h.clientCertificateVerifySent)
	case RoleServer:
		if h.state != StateServerFlight {
			return false
		}
		return !h.serverCertificateSent || h.serverCertificateVerifySent
	default:
		return false
	}
}

// HandshakeTrafficSecrets returns the client/server handshake traffic secrets.
func (h *Handshake) HandshakeTrafficSecrets() (TrafficSecrets, error) {
	h.mu.Lock()
	defer h.mu.Unlock()
	if !h.haveHandshakeSecrets {
		return TrafficSecrets{}, ErrKeyUnavailable
	}
	return h.handshakeSecrets.clone(), nil
}

// ApplicationTrafficSecrets returns the generation-zero application secrets.
func (h *Handshake) ApplicationTrafficSecrets() (TrafficSecrets, error) {
	h.mu.Lock()
	defer h.mu.Unlock()
	if !h.haveApplicationSecrets {
		return TrafficSecrets{}, ErrKeyUnavailable
	}
	return h.applicationSecrets.clone(), nil
}

func (h *Handshake) ExporterMasterSecret() ([]byte, error) {
	h.mu.Lock()
	defer h.mu.Unlock()
	if h.exporterMasterSecret == nil {
		return nil, ErrKeyUnavailable
	}
	return cloneBytes(h.exporterMasterSecret), nil
}

func (h *Handshake) ResumptionMasterSecret() ([]byte, error) {
	h.mu.Lock()
	defer h.mu.Unlock()
	if h.resumptionMasterSecret == nil {
		return nil, ErrKeyUnavailable
	}
	return cloneBytes(h.resumptionMasterSecret), nil
}

// HandshakeRecordLayer builds a record layer using the current handshake keys.
func (h *Handshake) HandshakeRecordLayer() (*RecordLayer, error) {
	h.mu.Lock()
	defer h.mu.Unlock()
	if !h.haveHandshakeSecrets {
		return nil, ErrKeyUnavailable
	}
	read, write := h.directionalSecretsLocked(h.handshakeSecrets)
	return NewRecordLayer(h.suite, read, write)
}

// ApplicationRecordLayer builds a record layer using application keys. Read and
// write directions start at sequence number zero and are independent.
func (h *Handshake) ApplicationRecordLayer() (*RecordLayer, error) {
	h.mu.Lock()
	defer h.mu.Unlock()
	if !h.haveApplicationSecrets {
		return nil, ErrKeyUnavailable
	}
	read, write := h.directionalSecretsLocked(h.applicationSecrets)
	return NewRecordLayer(h.suite, read, write)
}

func (h *Handshake) directionalSecretsLocked(secrets TrafficSecrets) (read, write []byte) {
	if h.role == RoleClient {
		return secrets.Server, secrets.Client
	}
	return secrets.Client, secrets.Server
}

// HandleCompatibilityCCS processes a middlebox-compatibility
// ChangeCipherSpec. It is ignored during the handshake and rejected once the
// handshake has completed.
func (h *Handshake) HandleCompatibilityCCS(payload []byte) error {
	h.mu.Lock()
	defer h.mu.Unlock()
	if h.state == StateComplete {
		return protocolError(AlertUnexpectedMessage, ErrChangeCipherSpec,
			"ChangeCipherSpec after handshake completion")
	}
	if len(payload) != 1 || payload[0] != 1 {
		return protocolError(AlertUnexpectedMessage, ErrChangeCipherSpec,
			"compatibility ChangeCipherSpec must contain a single 0x01 byte")
	}
	return nil
}

// ReadRecord dispatches an already-decrypted record by content type. CCS
// records are ignored per compatibility rules; handshake records are processed;
// all other content types are rejected by this handshake-level helper.
func (h *Handshake) ReadRecord(contentType ContentType, payload []byte) error {
	switch contentType {
	case ContentTypeChangeCipherSpec:
		return h.HandleCompatibilityCCS(payload)
	case ContentTypeHandshake:
		return h.ReadHandshake(payload)
	default:
		return protocolError(AlertUnexpectedMessage, ErrUnexpectedMessage,
			"unexpected %s record during handshake", contentType)
	}
}

// CompatibilityChangeCipherSpec returns the one-byte CCS payload used for
// middlebox compatibility mode.
func CompatibilityChangeCipherSpec() []byte {
	return []byte{1}
}

// SendKeyUpdate emits an application-traffic-protected KeyUpdate. It is only
// valid after the handshake is complete. The returned record must be sent
// before the next application record.
func (h *Handshake) SendKeyUpdate(layer *RecordLayer, request KeyUpdateRequest) ([]byte, error) {
	if !h.Complete() {
		return nil, fmt.Errorf("%w: KeyUpdate before handshake completion", ErrHandshakeState)
	}
	return layer.SendKeyUpdate(request)
}

// HandleKeyUpdate processes a peer KeyUpdate after the handshake is complete.
// When the peer requested an update, the returned record is the automatically
// generated reply sealed with the old write keys; the write generation has
// already advanced and the write sequence has been reset to zero.
func (h *Handshake) HandleKeyUpdate(layer *RecordLayer, message []byte) ([]byte, error) {
	if !h.Complete() {
		return nil, fmt.Errorf("%w: KeyUpdate before handshake completion", ErrHandshakeState)
	}
	return layer.HandleKeyUpdate(message)
}
