package csmssecurity

import (
	"crypto/rand"
	"crypto/subtle"
	"crypto/x509"
	"fmt"
	"sync"
	"time"
)

// CertificateState is a lifecycle state for a device credential.
type CertificateState string

const (
	// CertificateStateUnprovisioned means no certificate has been issued.
	CertificateStateUnprovisioned CertificateState = "unprovisioned"
	// CertificateStateIssued means the certificate has been signed but has
	// not yet been activated.
	CertificateStateIssued CertificateState = "issued"
	// CertificateStateActive means the certificate is the current credential.
	CertificateStateActive CertificateState = "active"
	// CertificateStateRotationPending means a replacement certificate has
	// been signed and is awaiting activation. The old certificate remains
	// active until CompleteRotation succeeds.
	CertificateStateRotationPending CertificateState = "rotation_pending"
	// CertificateStateRevoked is terminal. A new identity or an
	// administrative re-enrollment is required to leave this state.
	CertificateStateRevoked CertificateState = "revoked"
)

// CertificateEvent is an auditable lifecycle action.
type CertificateEvent string

const (
	CertificateEventIssue            CertificateEvent = "issue"
	CertificateEventActivate         CertificateEvent = "activate"
	CertificateEventBeginRotation    CertificateEvent = "begin_rotation"
	CertificateEventCompleteRotation CertificateEvent = "complete_rotation"
	CertificateEventCancelRotation   CertificateEvent = "cancel_rotation"
	CertificateEventRevoke           CertificateEvent = "revoke"
)

// NextCertificateState returns the only legal target state for an event.
// Revoked is terminal, rotations cannot be started from issued credentials,
// and a second restart into rotation_pending is never legal.
func NextCertificateState(from CertificateState, event CertificateEvent) (CertificateState, bool) {
	switch from {
	case CertificateStateUnprovisioned:
		if event == CertificateEventIssue {
			return CertificateStateIssued, true
		}
	case CertificateStateIssued:
		switch event {
		case CertificateEventActivate:
			return CertificateStateActive, true
		case CertificateEventRevoke:
			return CertificateStateRevoked, true
		}
	case CertificateStateActive:
		switch event {
		case CertificateEventBeginRotation:
			return CertificateStateRotationPending, true
		case CertificateEventRevoke:
			return CertificateStateRevoked, true
		}
	case CertificateStateRotationPending:
		switch event {
		case CertificateEventCompleteRotation, CertificateEventCancelRotation:
			return CertificateStateActive, true
		case CertificateEventRevoke:
			return CertificateStateRevoked, true
		}
	}
	return "", false
}

// CertificateStatus is a copy of audit-safe lifecycle metadata. Private keys
// and DER payloads are deliberately not exposed here.
type CertificateStatus struct {
	DeviceID      string
	State         CertificateState
	ActiveSerial  string
	PendingSerial string
	LastSerial    string
	UpdatedAt     time.Time
	Revision      uint64
}

// CertificateIssuance returns both the new certificate material and the
// resulting lifecycle state.
type CertificateIssuance struct {
	Status      CertificateStatus
	Certificate *x509.Certificate
	DER         []byte
}

// CertificateManagerConfig controls certificate validity and rotation
// challenge lifetime. Zero values select secure defaults.
type CertificateManagerConfig struct {
	Validity     time.Duration
	ChallengeTTL time.Duration
	Now          func() time.Time
}

// CertificateManager owns the device certificate state machine. All methods
// are concurrency-safe, and failed guards leave state unchanged.
type CertificateManager struct {
	mu           sync.Mutex
	ca           *CertificateAuthority
	devices      map[string]*certificateEntry
	validity     time.Duration
	challengeTTL time.Duration
	now          func() time.Time
}

type certificateEntry struct {
	deviceID        string
	state           CertificateState
	active          *x509.Certificate
	pending         *x509.Certificate
	challenge       []byte
	challengeExpiry time.Time
	updatedAt       time.Time
	revision        uint64
}

// NewCertificateManager creates a manager with a one-year validity period and
// five-minute rotation challenges.
func NewCertificateManager(ca *CertificateAuthority) (*CertificateManager, error) {
	return NewCertificateManagerWithConfig(ca, CertificateManagerConfig{})
}

// NewCertificateManagerWithConfig creates a configured manager.
func NewCertificateManagerWithConfig(ca *CertificateAuthority, config CertificateManagerConfig) (*CertificateManager, error) {
	if ca == nil || ca.root == nil {
		return nil, fmt.Errorf("%w: certificate authority is required", ErrInvalidConfiguration)
	}
	if config.Validity <= 0 {
		config.Validity = 365 * 24 * time.Hour
	}
	if config.ChallengeTTL <= 0 {
		config.ChallengeTTL = 5 * time.Minute
	}
	if config.Now == nil {
		config.Now = ca.now
	}
	if config.Now == nil {
		config.Now = time.Now
	}
	return &CertificateManager{
		ca:           ca,
		devices:      make(map[string]*certificateEntry),
		validity:     config.Validity,
		challengeTTL: config.ChallengeTTL,
		now:          config.Now,
	}, nil
}

// Issue signs a first certificate and moves unprovisioned -> issued. The
// certificate is not usable as the active credential until Activate.
func (m *CertificateManager) Issue(deviceID string, csr []byte) (*CertificateIssuance, error) {
	if m == nil || m.ca == nil {
		return nil, fmt.Errorf("%w: uninitialized certificate manager", ErrInvalidConfiguration)
	}
	if err := validateStationID(deviceID); err != nil {
		return nil, err
	}

	m.mu.Lock()
	defer m.mu.Unlock()

	if existing := m.devices[deviceID]; existing != nil {
		return nil, stateTransitionError(existing.state, CertificateEventIssue)
	}
	if _, ok := NextCertificateState(CertificateStateUnprovisioned, CertificateEventIssue); !ok {
		return nil, stateTransitionError(CertificateStateUnprovisioned, CertificateEventIssue)
	}

	issued, err := m.ca.IssueCSR(csr, deviceID, m.validity)
	if err != nil {
		return nil, err
	}
	now := m.now()
	if err := validateLeafAgainstRoot(issued.Certificate, m.ca.root, deviceID, now); err != nil {
		return nil, err
	}
	storedActive, err := cloneCertificate(issued.Certificate)
	if err != nil {
		return nil, err
	}

	entry := &certificateEntry{
		deviceID:  deviceID,
		state:     CertificateStateIssued,
		active:    storedActive,
		updatedAt: now,
		revision:  1,
	}
	m.devices[deviceID] = entry
	return issuanceResult(entry, issued.Certificate, issued.DER), nil
}

// Activate moves issued -> active after rechecking that the certificate is
// still valid.
func (m *CertificateManager) Activate(deviceID string) (CertificateStatus, error) {
	m.mu.Lock()
	defer m.mu.Unlock()

	entry, err := m.requireEntry(deviceID)
	if err != nil {
		return CertificateStatus{}, err
	}
	if _, ok := NextCertificateState(entry.state, CertificateEventActivate); !ok {
		return CertificateStatus{}, stateTransitionError(entry.state, CertificateEventActivate)
	}
	if err := validateLeafAgainstRoot(entry.active, m.ca.root, deviceID, m.now()); err != nil {
		return CertificateStatus{}, err
	}
	entry.state = CertificateStateActive
	entry.updatedAt = m.now()
	entry.revision++
	return statusOf(entry), nil
}

// RotationChallenge returns a one-time random challenge. It is legal only
// while the credential is active. A new challenge invalidates the previous one.
func (m *CertificateManager) RotationChallenge(deviceID string) ([]byte, error) {
	m.mu.Lock()
	defer m.mu.Unlock()

	entry, err := m.requireEntry(deviceID)
	if err != nil {
		return nil, err
	}
	if entry.state != CertificateStateActive {
		return nil, stateTransitionError(entry.state, CertificateEventBeginRotation)
	}
	if err := validateLeafAgainstRoot(entry.active, m.ca.root, deviceID, m.now()); err != nil {
		return nil, err
	}
	challenge := make([]byte, 32)
	if _, err := rand.Read(challenge); err != nil {
		return nil, fmt.Errorf("%w: cannot generate rotation challenge: %v", ErrRotationProof, err)
	}
	entry.challenge = append([]byte(nil), challenge...)
	entry.challengeExpiry = m.now().Add(m.challengeTTL)
	return challenge, nil
}

// BeginRotation consumes a one-time challenge, proves possession of the old
// private key, signs the new CSR, and moves active -> rotation_pending. The
// existing active certificate remains authoritative until completion.
func (m *CertificateManager) BeginRotation(deviceID string, challenge, csr, oldKeyProof []byte) (*CertificateIssuance, error) {
	m.mu.Lock()
	defer m.mu.Unlock()

	entry, err := m.requireEntry(deviceID)
	if err != nil {
		return nil, err
	}
	if _, ok := NextCertificateState(entry.state, CertificateEventBeginRotation); !ok {
		return nil, stateTransitionError(entry.state, CertificateEventBeginRotation)
	}
	now := m.now()
	if err := validateLeafAgainstRoot(entry.active, m.ca.root, deviceID, now); err != nil {
		return nil, err
	}
	if len(entry.challenge) < 16 || now.After(entry.challengeExpiry) {
		return nil, fmt.Errorf("%w: rotation challenge is missing or expired", ErrRotationProof)
	}
	if subtle.ConstantTimeCompare(entry.challenge, challenge) != 1 {
		return nil, fmt.Errorf("%w: rotation challenge mismatch", ErrRotationProof)
	}

	newCSR, err := parseCertificateRequest(csr)
	if err != nil {
		return nil, err
	}
	if err := newCSR.CheckSignature(); err != nil {
		return nil, fmt.Errorf("%w: CSR signature is invalid: %v", ErrCertificateIssuance, err)
	}
	if newCSR.Subject.CommonName != deviceID {
		return nil, fmt.Errorf("%w: CSR common name does not match device identity", ErrCertificateIssuance)
	}
	if err := validateDevicePublicKey(newCSR.PublicKey); err != nil {
		return nil, err
	}
	newPublicDER, err := x509.MarshalPKIXPublicKey(newCSR.PublicKey)
	if err != nil {
		return nil, fmt.Errorf("%w: unsupported new public key: %v", ErrCertificateIssuance, err)
	}
	oldPublicDER, err := x509.MarshalPKIXPublicKey(entry.active.PublicKey)
	if err != nil {
		return nil, fmt.Errorf("%w: unsupported old public key: %v", ErrCertificateIssuance, err)
	}
	if bytesEqual(oldPublicDER, newPublicDER) {
		return nil, fmt.Errorf("%w: replacement certificate must use a new key", ErrRotationProof)
	}

	oldSerial := serialString(entry.active)
	message, err := CertificateRotationProofMessage(deviceID, oldSerial, newPublicDER, challenge)
	if err != nil {
		return nil, err
	}
	if err := verifyCertificateProof(entry.active, message, oldKeyProof); err != nil {
		return nil, fmt.Errorf("%w: old private key proof failed", err)
	}

	issued, err := m.ca.IssueCSR(csr, deviceID, m.validity)
	if err != nil {
		return nil, err
	}
	if err := validateLeafAgainstRoot(issued.Certificate, m.ca.root, deviceID, now); err != nil {
		return nil, err
	}
	if issued.Certificate.SerialNumber.Cmp(entry.active.SerialNumber) == 0 {
		return nil, fmt.Errorf("%w: replacement certificate reused the active serial", ErrCertificateIssuance)
	}
	storedPending, err := cloneCertificate(issued.Certificate)
	if err != nil {
		return nil, err
	}

	entry.state = CertificateStateRotationPending
	entry.pending = storedPending
	entry.challenge = nil
	entry.challengeExpiry = time.Time{}
	entry.updatedAt = now
	entry.revision++
	return issuanceResult(entry, issued.Certificate, issued.DER), nil
}

// CompleteRotation atomically promotes the pending certificate and discards
// the previous active credential reference.
func (m *CertificateManager) CompleteRotation(deviceID string) (CertificateStatus, error) {
	m.mu.Lock()
	defer m.mu.Unlock()

	entry, err := m.requireEntry(deviceID)
	if err != nil {
		return CertificateStatus{}, err
	}
	if _, ok := NextCertificateState(entry.state, CertificateEventCompleteRotation); !ok {
		return CertificateStatus{}, stateTransitionError(entry.state, CertificateEventCompleteRotation)
	}
	if entry.pending == nil {
		return CertificateStatus{}, fmt.Errorf("%w: no pending certificate", ErrCertificateState)
	}
	now := m.now()
	if err := validateLeafAgainstRoot(entry.pending, m.ca.root, deviceID, now); err != nil {
		return CertificateStatus{}, err
	}

	entry.active = entry.pending
	entry.pending = nil
	entry.challenge = nil
	entry.challengeExpiry = time.Time{}
	entry.state = CertificateStateActive
	entry.updatedAt = now
	entry.revision++
	return statusOf(entry), nil
}

// CancelRotation keeps the old credential active and discards the pending
// certificate without changing which key is trusted.
func (m *CertificateManager) CancelRotation(deviceID string) (CertificateStatus, error) {
	m.mu.Lock()
	defer m.mu.Unlock()

	entry, err := m.requireEntry(deviceID)
	if err != nil {
		return CertificateStatus{}, err
	}
	if _, ok := NextCertificateState(entry.state, CertificateEventCancelRotation); !ok {
		return CertificateStatus{}, stateTransitionError(entry.state, CertificateEventCancelRotation)
	}
	entry.pending = nil
	entry.challenge = nil
	entry.challengeExpiry = time.Time{}
	entry.state = CertificateStateActive
	entry.updatedAt = m.now()
	entry.revision++
	return statusOf(entry), nil
}

// Revoke moves any non-revoked, non-unprovisioned state to the terminal
// revoked state and clears all usable certificate material.
func (m *CertificateManager) Revoke(deviceID string) (CertificateStatus, error) {
	m.mu.Lock()
	defer m.mu.Unlock()

	entry, err := m.requireEntry(deviceID)
	if err != nil {
		return CertificateStatus{}, err
	}
	if _, ok := NextCertificateState(entry.state, CertificateEventRevoke); !ok {
		return CertificateStatus{}, stateTransitionError(entry.state, CertificateEventRevoke)
	}

	lastSerial := ""
	if entry.active != nil {
		lastSerial = entry.active.SerialNumber.String()
	} else if entry.pending != nil {
		lastSerial = entry.pending.SerialNumber.String()
	}
	entry.state = CertificateStateRevoked
	entry.active = nil
	entry.pending = nil
	entry.challenge = nil
	entry.challengeExpiry = time.Time{}
	entry.updatedAt = m.now()
	entry.revision++
	status := statusOf(entry)
	status.LastSerial = lastSerial
	return status, nil
}

// Status returns a snapshot. Missing devices are reported as unprovisioned.
func (m *CertificateManager) Status(deviceID string) CertificateStatus {
	if m == nil {
		return CertificateStatus{DeviceID: deviceID, State: CertificateStateUnprovisioned}
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	entry := m.devices[deviceID]
	if entry == nil {
		return CertificateStatus{DeviceID: deviceID, State: CertificateStateUnprovisioned}
	}
	return statusOf(entry)
}

// VerifyActiveCertificate checks that a certificate is the one currently
// authorized by this device's state machine. Gateways should call this after
// TLS chain verification so a superseded or revoked certificate cannot
// continue to authenticate merely because its CA signature remains valid.
func (m *CertificateManager) VerifyActiveCertificate(deviceID string, der []byte) (*x509.Certificate, error) {
	m.mu.Lock()
	defer m.mu.Unlock()

	entry, err := m.requireEntry(deviceID)
	if err != nil {
		return nil, err
	}
	if entry.state != CertificateStateActive || entry.active == nil {
		return nil, fmt.Errorf("%w: device has no active certificate", ErrCertificateState)
	}
	cert, err := x509.ParseCertificate(der)
	if err != nil {
		return nil, fmt.Errorf("%w: malformed certificate: %v", ErrClientCertificate, err)
	}
	if err := validateLeafAgainstRoot(cert, m.ca.root, deviceID, m.now()); err != nil {
		return nil, err
	}
	if cert.SerialNumber.Cmp(entry.active.SerialNumber) != 0 || !publicKeysEqual(cert.PublicKey, entry.active.PublicKey) {
		return nil, fmt.Errorf("%w: certificate is not the active device credential", ErrCertificateState)
	}
	return cloneCertificate(cert)
}

func (m *CertificateManager) requireEntry(deviceID string) (*certificateEntry, error) {
	if m == nil || m.ca == nil {
		return nil, fmt.Errorf("%w: uninitialized certificate manager", ErrInvalidConfiguration)
	}
	if err := validateStationID(deviceID); err != nil {
		return nil, err
	}
	entry := m.devices[deviceID]
	if entry == nil {
		return nil, fmt.Errorf("%w: device has no certificate lifecycle record", ErrCertificateState)
	}
	return entry, nil
}

func stateTransitionError(from CertificateState, event CertificateEvent) error {
	return fmt.Errorf("%w: event %q is not legal from state %q", ErrCertificateState, event, from)
}

func cloneCertificate(cert *x509.Certificate) (*x509.Certificate, error) {
	if cert == nil {
		return nil, fmt.Errorf("%w: nil certificate", ErrCertificateIssuance)
	}
	clone, err := x509.ParseCertificate(cert.Raw)
	if err != nil {
		return nil, fmt.Errorf("%w: cannot clone certificate: %v", ErrCertificateIssuance, err)
	}
	return clone, nil
}

func issuanceResult(entry *certificateEntry, cert *x509.Certificate, der []byte) *CertificateIssuance {
	return &CertificateIssuance{
		Status:      statusOf(entry),
		Certificate: cert,
		DER:         append([]byte(nil), der...),
	}
}

func statusOf(entry *certificateEntry) CertificateStatus {
	status := CertificateStatus{
		DeviceID:  entry.deviceID,
		State:     entry.state,
		UpdatedAt: entry.updatedAt,
		Revision:  entry.revision,
	}
	if entry.active != nil {
		status.ActiveSerial = serialString(entry.active)
		status.LastSerial = status.ActiveSerial
	}
	if entry.pending != nil {
		status.PendingSerial = serialString(entry.pending)
		status.LastSerial = status.PendingSerial
	}
	return status
}

func serialString(cert *x509.Certificate) string {
	if cert == nil || cert.SerialNumber == nil {
		return ""
	}
	return cert.SerialNumber.Text(16)
}

func bytesEqual(a, b []byte) bool {
	return subtle.ConstantTimeCompare(a, b) == 1
}
