package tls13

import (
	"bytes"
	"crypto/hmac"
	"crypto/subtle"
	"fmt"
)

// TrafficSecrets is a pair of unidirectional TLS 1.3 traffic secrets.
type TrafficSecrets struct {
	Client []byte
	Server []byte
}

func (s TrafficSecrets) clone() TrafficSecrets {
	return TrafficSecrets{Client: cloneBytes(s.Client), Server: cloneBytes(s.Server)}
}

// KeySchedule implements the RFC 8446, Section 7.1 key schedule. A KeySchedule
// is stateful: each derivation step exposes the previous stage's secret and
// stores the new one. The zero value is not usable; use NewKeySchedule.
type KeySchedule struct {
	suite CipherSuite

	earlySecret     []byte
	handshakeSecret []byte
	masterSecret    []byte

	clientHandshakeTrafficSecret   []byte
	serverHandshakeTrafficSecret   []byte
	clientApplicationTrafficSecret []byte
	serverApplicationTrafficSecret []byte
	exporterMasterSecret           []byte
	resumptionMasterSecret         []byte
}

// NewKeySchedule initializes the early secret. A nil or empty psk means that
// no PSK is in use, in which case RFC 8446 specifies Hash.length zero bytes.
func NewKeySchedule(suite CipherSuite, psk []byte) (*KeySchedule, error) {
	if !suite.Valid() {
		return nil, ErrInvalidCipherSuite
	}
	if len(psk) == 0 {
		psk = make([]byte, suite.HashSize())
	}
	ks := &KeySchedule{suite: suite}
	ks.earlySecret = HKDFExtract(suite.Hash(), nil, psk)
	return ks, nil
}

func (ks *KeySchedule) Suite() CipherSuite { return ks.suite }

func (ks *KeySchedule) EarlySecret() []byte {
	return cloneBytes(ks.earlySecret)
}

func (ks *KeySchedule) HandshakeSecret() []byte {
	return cloneBytes(ks.handshakeSecret)
}

func (ks *KeySchedule) MasterSecret() []byte {
	return cloneBytes(ks.masterSecret)
}

// DerivedSecret computes Derive-Secret(., "derived", "").
func (ks *KeySchedule) DerivedSecret(from []byte) ([]byte, error) {
	emptyHash := ks.suite.NewHash()
	_, _ = emptyHash.Write(nil)
	return ExpandLabel(ks.suite, from, "derived", emptyHash.Sum(nil), ks.suite.HashSize())
}

// DeriveHandshakeSecret computes:
//
//	Handshake Secret = HKDF-Extract(Derive-Secret(Early Secret, "derived", ""),
//	                                (EC)DHE)
//
// An empty sharedSecret is valid for a PSK-only handshake.
func (ks *KeySchedule) DeriveHandshakeSecret(sharedSecret []byte) ([]byte, error) {
	if len(ks.earlySecret) == 0 {
		return nil, ErrKeyUnavailable
	}
	derived, err := ks.DerivedSecret(ks.earlySecret)
	if err != nil {
		return nil, err
	}
	ks.handshakeSecret = HKDFExtract(ks.suite.Hash(), derived, sharedSecret)
	return cloneBytes(ks.handshakeSecret), nil
}

// DeriveHandshakeTrafficSecrets derives client_handshake_traffic_secret and
// server_handshake_traffic_secret from the current handshake secret.
func (ks *KeySchedule) DeriveHandshakeTrafficSecrets(transcriptHash []byte) (TrafficSecrets, error) {
	if len(ks.handshakeSecret) == 0 {
		return TrafficSecrets{}, ErrKeyUnavailable
	}
	client, err := DeriveSecret(ks.suite, ks.handshakeSecret, "c hs traffic", transcriptHash)
	if err != nil {
		return TrafficSecrets{}, err
	}
	server, err := DeriveSecret(ks.suite, ks.handshakeSecret, "s hs traffic", transcriptHash)
	if err != nil {
		return TrafficSecrets{}, err
	}
	ks.clientHandshakeTrafficSecret = client
	ks.serverHandshakeTrafficSecret = server
	return TrafficSecrets{Client: cloneBytes(client), Server: cloneBytes(server)}, nil
}

// DeriveMasterSecret computes:
//
//	Master Secret = HKDF-Extract(Derive-Secret(Handshake Secret, "derived", ""),
//	                             0)
func (ks *KeySchedule) DeriveMasterSecret() ([]byte, error) {
	if len(ks.handshakeSecret) == 0 {
		return nil, ErrKeyUnavailable
	}
	derived, err := ks.DerivedSecret(ks.handshakeSecret)
	if err != nil {
		return nil, err
	}
	zeros := make([]byte, ks.suite.HashSize())
	ks.masterSecret = HKDFExtract(ks.suite.Hash(), derived, zeros)
	return cloneBytes(ks.masterSecret), nil
}

// DeriveApplicationTrafficSecrets derives the generation-zero client and server
// application traffic secrets. transcriptHash must cover ClientHello through
// server Finished.
func (ks *KeySchedule) DeriveApplicationTrafficSecrets(transcriptHash []byte) (TrafficSecrets, error) {
	if len(ks.masterSecret) == 0 {
		if _, err := ks.DeriveMasterSecret(); err != nil {
			return TrafficSecrets{}, err
		}
	}
	client, err := DeriveSecret(ks.suite, ks.masterSecret, "c ap traffic", transcriptHash)
	if err != nil {
		return TrafficSecrets{}, err
	}
	server, err := DeriveSecret(ks.suite, ks.masterSecret, "s ap traffic", transcriptHash)
	if err != nil {
		return TrafficSecrets{}, err
	}
	ks.clientApplicationTrafficSecret = client
	ks.serverApplicationTrafficSecret = server
	return TrafficSecrets{Client: cloneBytes(client), Server: cloneBytes(server)}, nil
}

// DeriveExporterMasterSecret derives exporter_master_secret.
func (ks *KeySchedule) DeriveExporterMasterSecret(transcriptHash []byte) ([]byte, error) {
	if len(ks.masterSecret) == 0 {
		if _, err := ks.DeriveMasterSecret(); err != nil {
			return nil, err
		}
	}
	secret, err := DeriveSecret(ks.suite, ks.masterSecret, "exp master", transcriptHash)
	if err != nil {
		return nil, err
	}
	ks.exporterMasterSecret = secret
	return cloneBytes(secret), nil
}

// DeriveResumptionMasterSecret derives resumption_master_secret.
func (ks *KeySchedule) DeriveResumptionMasterSecret(transcriptHash []byte) ([]byte, error) {
	if len(ks.masterSecret) == 0 {
		if _, err := ks.DeriveMasterSecret(); err != nil {
			return nil, err
		}
	}
	secret, err := DeriveSecret(ks.suite, ks.masterSecret, "res master", transcriptHash)
	if err != nil {
		return nil, err
	}
	ks.resumptionMasterSecret = secret
	return cloneBytes(secret), nil
}

// BinderKey derives the "res binder" or "ext binder" key. The transcript for
// this derivation is the empty message sequence, so its context is Hash("").
func (ks *KeySchedule) BinderKey(external bool) ([]byte, error) {
	if len(ks.earlySecret) == 0 {
		return nil, ErrKeyUnavailable
	}
	h := ks.suite.NewHash()
	_, _ = h.Write(nil)
	label := "res binder"
	if external {
		label = "ext binder"
	}
	return ExpandLabel(ks.suite, ks.earlySecret, label, h.Sum(nil), ks.suite.HashSize())
}

// ClientEarlyTrafficSecret derives "c e traffic" using the ClientHello hash.
func (ks *KeySchedule) ClientEarlyTrafficSecret(clientHelloHash []byte) ([]byte, error) {
	if len(ks.earlySecret) == 0 {
		return nil, ErrKeyUnavailable
	}
	return DeriveSecret(ks.suite, ks.earlySecret, "c e traffic", clientHelloHash)
}

// EarlyExporterMasterSecret derives "e exp master" using the ClientHello hash.
func (ks *KeySchedule) EarlyExporterMasterSecret(clientHelloHash []byte) ([]byte, error) {
	if len(ks.earlySecret) == 0 {
		return nil, ErrKeyUnavailable
	}
	return DeriveSecret(ks.suite, ks.earlySecret, "e exp master", clientHelloHash)
}

func (ks *KeySchedule) ClientHandshakeTrafficSecret() []byte {
	return cloneBytes(ks.clientHandshakeTrafficSecret)
}

func (ks *KeySchedule) ServerHandshakeTrafficSecret() []byte {
	return cloneBytes(ks.serverHandshakeTrafficSecret)
}

func (ks *KeySchedule) ClientApplicationTrafficSecret() []byte {
	return cloneBytes(ks.clientApplicationTrafficSecret)
}

func (ks *KeySchedule) ServerApplicationTrafficSecret() []byte {
	return cloneBytes(ks.serverApplicationTrafficSecret)
}

func (ks *KeySchedule) ExporterMasterSecret() []byte {
	return cloneBytes(ks.exporterMasterSecret)
}

func (ks *KeySchedule) ResumptionMasterSecret() []byte {
	return cloneBytes(ks.resumptionMasterSecret)
}

// FinishedKey implements:
//
//	finished_key = HKDF-Expand-Label(BaseKey, "finished", "", Hash.length)
func FinishedKey(suite CipherSuite, baseKey []byte) ([]byte, error) {
	if !suite.Valid() {
		return nil, ErrInvalidCipherSuite
	}
	return ExpandLabel(suite, baseKey, "finished", nil, suite.HashSize())
}

// FinishedVerifyData computes HMAC(finished_key, transcriptHash).
func FinishedVerifyData(suite CipherSuite, baseKey, transcriptHash []byte) ([]byte, error) {
	if len(transcriptHash) != suite.HashSize() {
		return nil, fmt.Errorf("%w: transcript hash is %d bytes, want %d", ErrInvalidLength, len(transcriptHash), suite.HashSize())
	}
	finishedKey, err := FinishedKey(suite, baseKey)
	if err != nil {
		return nil, err
	}
	mac := hmac.New(suite.Hash(), finishedKey)
	_, _ = mac.Write(transcriptHash)
	return mac.Sum(nil), nil
}

// VerifyFinishedData compares verifyData in constant time.
func VerifyFinishedData(suite CipherSuite, baseKey, transcriptHash, verifyData []byte) error {
	expected, err := FinishedVerifyData(suite, baseKey, transcriptHash)
	if err != nil {
		return err
	}
	if len(expected) != len(verifyData) || subtle.ConstantTimeCompare(expected, verifyData) != 1 {
		return ErrFinishedVerification
	}
	return nil
}

// UpdateTrafficSecret implements:
//
//	traffic_secret_N+1 = HKDF-Expand-Label(traffic_secret_N,
//	                                       "traffic upd", "", Hash.length)
func UpdateTrafficSecret(suite CipherSuite, trafficSecret []byte) ([]byte, error) {
	if !suite.Valid() {
		return nil, ErrInvalidCipherSuite
	}
	if len(trafficSecret) != suite.HashSize() {
		return nil, fmt.Errorf("%w: got %d bytes, want %d", ErrTrafficSecretLength, len(trafficSecret), suite.HashSize())
	}
	return ExpandLabel(suite, trafficSecret, "traffic upd", nil, suite.HashSize())
}

// TrafficKeyUpdate is an alias for UpdateTrafficSecret.
func TrafficKeyUpdate(suite CipherSuite, trafficSecret []byte) ([]byte, error) {
	return UpdateTrafficSecret(suite, trafficSecret)
}

// TrafficKeyIV derives the record-protection key and IV from a traffic secret.
func TrafficKeyIV(suite CipherSuite, trafficSecret []byte) (key, iv []byte, err error) {
	if !suite.Valid() {
		return nil, nil, ErrInvalidCipherSuite
	}
	if len(trafficSecret) != suite.HashSize() {
		return nil, nil, fmt.Errorf("%w: got %d bytes, want %d", ErrTrafficSecretLength, len(trafficSecret), suite.HashSize())
	}
	key, err = ExpandLabel(suite, trafficSecret, "key", nil, suite.KeySize())
	if err != nil {
		return nil, nil, err
	}
	iv, err = ExpandLabel(suite, trafficSecret, "iv", nil, suite.IVSize())
	if err != nil {
		return nil, nil, err
	}
	return key, iv, nil
}

// DeriveEarlySecret is the stateless form of the first key schedule step.
func DeriveEarlySecret(suite CipherSuite, psk []byte) ([]byte, error) {
	if !suite.Valid() {
		return nil, ErrInvalidCipherSuite
	}
	if len(psk) == 0 {
		psk = make([]byte, suite.HashSize())
	}
	return HKDFExtract(suite.Hash(), nil, psk), nil
}

// DeriveHandshakeSecretFromEarly is the stateless handshake-secret step.
func DeriveHandshakeSecretFromEarly(suite CipherSuite, earlySecret, sharedSecret []byte) ([]byte, error) {
	if !suite.Valid() {
		return nil, ErrInvalidCipherSuite
	}
	h := suite.NewHash()
	_, _ = h.Write(nil)
	derived, err := ExpandLabel(suite, earlySecret, "derived", h.Sum(nil), suite.HashSize())
	if err != nil {
		return nil, err
	}
	return HKDFExtract(suite.Hash(), derived, sharedSecret), nil
}

// DeriveMasterSecretFromHandshake is the stateless master-secret step.
func DeriveMasterSecretFromHandshake(suite CipherSuite, handshakeSecret []byte) ([]byte, error) {
	if !suite.Valid() {
		return nil, ErrInvalidCipherSuite
	}
	h := suite.NewHash()
	_, _ = h.Write(nil)
	derived, err := ExpandLabel(suite, handshakeSecret, "derived", h.Sum(nil), suite.HashSize())
	if err != nil {
		return nil, err
	}
	return HKDFExtract(suite.Hash(), derived, make([]byte, suite.HashSize())), nil
}

func cloneBytes(b []byte) []byte {
	if b == nil {
		return nil
	}
	return bytes.Clone(b)
}
