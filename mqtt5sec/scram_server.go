package mqtt5sec

import (
	"crypto/hmac"
	"encoding/base64"
	"errors"
	"fmt"
	"strconv"
	"strings"
)

// Credential is a stored SCRAM-SHA-256 account. SaltedPassword is the
// PBKDF2-derived key; Salt and Iterations must be echoed to the client and
// are re-checked during the exchange.
type Credential struct {
	Username       string
	Salt           []byte
	Iterations     int
	SaltedPassword []byte
}

// DeriveCredential computes the SCRAM-SHA-256 salted password for storage.
func DeriveCredential(username, password string, salt []byte, iterations int) *Credential {
	if iterations <= 0 {
		iterations = defaultIterations
	}
	salted := pbkdf2HMACSHA256([]byte(password), salt, iterations, sha256Size)
	return &Credential{
		Username:       username,
		Salt:           append([]byte(nil), salt...),
		Iterations:     iterations,
		SaltedPassword: salted,
	}
}

// CredentialStore resolves usernames to stored credentials.
type CredentialStore interface {
	Credential(username string) (*Credential, error)
}

// MemoryStore is a map-backed CredentialStore.
type MemoryStore struct {
	users map[string]*Credential
}

// NewMemoryStore creates an in-memory credential store.
func NewMemoryStore(creds ...*Credential) *MemoryStore {
	m := &MemoryStore{users: map[string]*Credential{}}
	for _, c := range creds {
		m.users[c.Username] = c
	}
	return m
}

// Credential implements CredentialStore.
func (m *MemoryStore) Credential(username string) (*Credential, error) {
	if c, ok := m.users[username]; ok {
		return c, nil
	}
	return nil, fmt.Errorf("%w: %s", ErrUnknownUser, username)
}

// SCRAM exchange states (the inner SASL state machine).
const (
	ScramStateNew     = "new"
	ScramStateFirst   = "client-first-received"
	ScramStateFinal   = "client-final-received"
	ScramStateSuccess = "success"
	ScramStateFailed  = "failed"
)

// ServerSession tracks one in-progress SCRAM-SHA-256 authentication.
type ServerSession struct {
	state string

	username        string
	cred            *Credential
	clientNonce     string
	serverNonce     string
	fullNonce       string
	clientFirstBare string
	serverFirst     string
	authMessage     string
	serverKey       []byte
}

// State returns the current SCRAM exchange state.
func (s *ServerSession) State() string { return s.state }

// FullNonce returns the combined client+server nonce once established.
func (s *ServerSession) FullNonce() string { return s.fullNonce }

// ServerKey returns the stored/derived server key after a successful exchange.
func (s *ServerSession) ServerKey() []byte { return s.serverKey }

// AuthMessage returns the completed SCRAM AuthMessage.
func (s *ServerSession) AuthMessage() string { return s.authMessage }

// SCRAMAuthenticator creates SCRAM-SHA-256 server sessions.
type SCRAMAuthenticator struct {
	store CredentialStore
}

// NewSCRAMAuthenticator builds an authenticator backed by store.
func NewSCRAMAuthenticator(store CredentialStore) *SCRAMAuthenticator {
	return &SCRAMAuthenticator{store: store}
}

// Start processes the client-first message and returns the server-first
// message to place in AUTH Authentication Data. The server nonce is created
// by appending random material to the client nonce, binding the exchange.
func (a *SCRAMAuthenticator) Start(clientFirst string) (*ServerSession, []byte, error) {
	cf, err := parseClientFirst(clientFirst)
	if err != nil {
		return nil, nil, err
	}
	cred, err := a.store.Credential(cf.Username)
	if err != nil {
		// Do not reveal user enumeration: fail the exchange generically.
		if errors.Is(err, ErrUnknownUser) {
			return nil, nil, ErrSCRAMProof
		}
		return nil, nil, err
	}
	suffix, err := randomNonce(18)
	if err != nil {
		return nil, nil, err
	}
	sess := &ServerSession{
		state:           ScramStateFirst,
		username:        cf.Username,
		cred:            cred,
		clientNonce:     cf.ClientNonce,
		serverNonce:     suffix,
		fullNonce:       cf.ClientNonce + suffix,
		clientFirstBare: cf.Bare,
	}
	sess.serverFirst = strings.Join([]string{
		"r=" + sess.fullNonce,
		"s=" + b64(cred.Salt),
		"i=" + strconv.Itoa(cred.Iterations),
	}, ",")
	return sess, []byte(sess.serverFirst), nil
}

// HandleClientFinal validates the client-final message: nonce binding,
// channel-binding, the salt against stored state and the client proof. On
// success it returns the server-final message carrying the server signature.
func (s *ServerSession) HandleClientFinal(clientFinal string) ([]byte, error) {
	if s.state != ScramStateFirst {
		return nil, fmt.Errorf("%w: expected client-first to precede client-final", ErrSCRAMMalformed)
	}
	cf, err := parseClientFinal(clientFinal)
	if err != nil {
		s.fail()
		return nil, err
	}

	// 1. Nonce must be exactly the server-issued full nonce.
	if cf.Nonce != s.fullNonce {
		s.fail()
		return nil, ErrSCRAMNonce
	}

	// 2. Channel binding must be base64("n,,") for the unsupported-CB header.
	wantCB := base64.StdEncoding.EncodeToString([]byte("n,,"))
	if cf.ChannelBinding != wantCB {
		s.fail()
		return nil, fmt.Errorf("%w: channel binding mismatch", ErrSCRAMMalformed)
	}

	cred := s.cred

	// 3. Re-derive against the echoed server-first and verify the salt. The
	// client never sends the salt directly; ensure the stored salt is what
	// was committed in Start() and still matches the credential.
	if salt, _, perr := parseServerFirst(s.serverFirst, s.fullNonce); perr != nil {
		s.fail()
		return nil, perr
	} else if err := VerifySalt(cred.Salt, salt); err != nil {
		s.fail()
		return nil, err
	}

	// 4. Build the AuthMessage and verify the client proof.
	s.authMessage = strings.Join([]string{
		s.clientFirstBare,
		s.serverFirst,
		cf.MessageWOP,
	}, ",")

	clientKey := hMAC(cred.SaltedPassword, []byte("Client Key"))
	storedKey := hashSHA256(clientKey)
	clientSignature := hMAC(storedKey, []byte(s.authMessage))
	expectedProof := xorBytes(clientKey, clientSignature)
	if !hmac.Equal(cf.Proof, expectedProof) {
		s.fail()
		return nil, ErrSCRAMProof
	}

	// 5. Emit the server signature for client verification.
	s.serverKey = hMAC(cred.SaltedPassword, []byte("Server Key"))
	serverSignature := hMAC(s.serverKey, []byte(s.authMessage))
	serverFinal := "v=" + b64(serverSignature)
	s.state = ScramStateSuccess
	return []byte(serverFinal), nil
}

func (s *ServerSession) fail() { s.state = ScramStateFailed }

// ClientKey/StoredKey/ServerKey helpers are exported for host-side testing.

// ComputeClientKey returns HMAC(SaltedPassword, "Client Key").
func ComputeClientKey(saltedPassword []byte) []byte {
	return hMAC(saltedPassword, []byte("Client Key"))
}

// ComputeServerKey returns HMAC(SaltedPassword, "Server Key").
func ComputeServerKey(saltedPassword []byte) []byte {
	return hMAC(saltedPassword, []byte("Server Key"))
}
