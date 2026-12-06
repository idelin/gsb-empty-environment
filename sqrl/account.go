package sqrl

import (
	"crypto/ed25519"
	"crypto/rand"
	"encoding/hex"
	"time"
)

// AccountStatus is the account state machine state.
type AccountStatus string

const (
	// StatusActive is the normal state: ident/login and all commands allowed
	// subject to signature checks.
	StatusActive AccountStatus = "active"
	// StatusDisabled is the temporary emergency stop set by disable; ident
	// is refused and enable requires a valid URS against the registered VUK.
	StatusDisabled AccountStatus = "disabled"
	// StatusRemoved is the terminal tombstone set by remove (URS-gated). The
	// record is retained so the identity cannot be silently re-enrolled and so
	// historical ownership checks keep working.
	StatusRemoved AccountStatus = "removed"
)

// Account is the server-side account state for one SQRL identity.
type Account struct {
	// ID is the stable internal account identifier.
	ID string
	// IDK is the currently registered identity Ed25519 public key.
	IDK ed25519.PublicKey
	// VUK is the registered verify-unlock Ed25519 public key. URS for
	// enable/remove must verify against this key.
	VUK ed25519.PublicKey
	// Status is the state-machine state.
	Status AccountStatus
	// History holds rotated-away identity keys, oldest first. Any pidk that
	// equals IDK or a History key proves historical ownership.
	History []ed25519.PublicKey
	// CreatedAt is the enrollment time.
	CreatedAt time.Time
	// UpdatedAt is the last state/key mutation time.
	UpdatedAt time.Time
}

// Clone returns a deep copy safe to hand to callers.
func (a *Account) Clone() *Account {
	if a == nil {
		return nil
	}
	clone := &Account{
		ID:        a.ID,
		IDK:       cloneKey(a.IDK),
		VUK:       cloneKey(a.VUK),
		Status:    a.Status,
		CreatedAt: a.CreatedAt,
		UpdatedAt: a.UpdatedAt,
	}
	if len(a.History) > 0 {
		clone.History = make([]ed25519.PublicKey, len(a.History))
		for i, key := range a.History {
			clone.History[i] = cloneKey(key)
		}
	}
	return clone
}

// HasIdentityKey reports whether key is the current IDK or one of the
// historical identity keys.
func (a *Account) HasIdentityKey(key ed25519.PublicKey) bool {
	if keysEqual(a.IDK, key) {
		return true
	}
	for _, old := range a.History {
		if keysEqual(old, key) {
			return true
		}
	}
	return false
}

func cloneKey(key ed25519.PublicKey) ed25519.PublicKey {
	if len(key) == 0 {
		return nil
	}
	return ed25519.PublicKey(append([]byte(nil), key...))
}

func keysEqual(a, b ed25519.PublicKey) bool {
	return len(a) == ed25519.PublicKeySize && len(b) == ed25519.PublicKeySize && string(a) == string(b)
}

func keyToken(key ed25519.PublicKey) string { return b64urlEncode(key) }

func newAccountID() string {
	var raw [12]byte
	if _, err := rand.Read(raw[:]); err != nil {
		// rand.Read failure is not recoverable in practice.
		panic("sqrl: crypto/rand unavailable for account id")
	}
	return "acct_" + hex.EncodeToString(raw[:])
}

// ProvisionAccount registers an account out of band (for example by the
// gateway's enrollment flow) with the given current identity key and the
// verify-unlock key used to authorize enable/remove. Both keys must be valid
// 32-byte Ed25519 public keys; vuk may be nil only if unlock operations are
// intentionally disabled until a VUK is registered.
//
// Provisioning rejects a key that already exists as a current or historical
// identity of any account.
func (e *Engine) ProvisionAccount(idk, vuk ed25519.PublicKey) (*Account, error) {
	if len(idk) != ed25519.PublicKeySize {
		return nil, ErrInvalidKey
	}
	if vuk != nil && len(vuk) != ed25519.PublicKeySize {
		return nil, ErrInvalidKey
	}
	e.mu.Lock()
	defer e.mu.Unlock()

	idToken := keyToken(idk)
	if _, exists := e.idIndex[idToken]; exists {
		return nil, ErrAccountExists
	}
	if _, exists := e.prevIndex[idToken]; exists {
		return nil, ErrAccountExists
	}
	now := e.now()
	account := &Account{
		ID:        newAccountID(),
		IDK:       cloneKey(idk),
		VUK:       cloneKey(vuk),
		Status:    StatusActive,
		CreatedAt: now,
		UpdatedAt: now,
	}
	e.accounts[account.ID] = account
	e.idIndex[idToken] = account.ID
	e.prevIndex[idToken] = account.ID
	if vuk != nil {
		// VUK is not an identity index; it is stored on the account only.
	}
	return account.Clone(), nil
}

// AccountByIDK returns a snapshot of the account whose *current* identity key
// equals idk. Tombstoned (removed) accounts remain reachable so callers can
// distinguish "unknown" from "removed".
func (e *Engine) AccountByIDK(idk ed25519.PublicKey) (*Account, bool) {
	e.mu.Lock()
	defer e.mu.Unlock()
	account := e.currentAccountLocked(idk)
	if account == nil {
		return nil, false
	}
	return account.Clone(), true
}

// AccountByPreviousIDK returns a snapshot of the account that owns pidk as a
// current or historical identity key.
func (e *Engine) AccountByPreviousIDK(pidk ed25519.PublicKey) (*Account, bool) {
	e.mu.Lock()
	defer e.mu.Unlock()
	account := e.previousAccountLocked(pidk)
	if account == nil {
		return nil, false
	}
	return account.Clone(), true
}

// Accounts returns snapshots of all accounts in the engine.
func (e *Engine) Accounts() []*Account {
	e.mu.Lock()
	defer e.mu.Unlock()
	out := make([]*Account, 0, len(e.accounts))
	for _, account := range e.accounts {
		out = append(out, account.Clone())
	}
	return out
}

func (e *Engine) currentAccountLocked(idk ed25519.PublicKey) *Account {
	if len(idk) != ed25519.PublicKeySize {
		return nil
	}
	accountID := e.idIndex[keyToken(idk)]
	if accountID == "" {
		return nil
	}
	return e.accounts[accountID]
}

func (e *Engine) previousAccountLocked(pidk ed25519.PublicKey) *Account {
	if len(pidk) != ed25519.PublicKeySize {
		return nil
	}
	accountID := e.prevIndex[keyToken(pidk)]
	if accountID == "" {
		return nil
	}
	return e.accounts[accountID]
}

// enrollLocked creates a first-contact account from a verified idk
// transaction. The optional vuk is adopted as the registered unlock key when
// provided. Caller must hold e.mu.
func (e *Engine) enrollLocked(idk, vuk ed25519.PublicKey, now time.Time) *Account {
	account := &Account{
		ID:        newAccountID(),
		IDK:       cloneKey(idk),
		VUK:       cloneKey(vuk),
		Status:    StatusActive,
		CreatedAt: now,
		UpdatedAt: now,
	}
	e.accounts[account.ID] = account
	e.idIndex[keyToken(account.IDK)] = account.ID
	e.prevIndex[keyToken(account.IDK)] = account.ID
	return account
}

// applyRotationLocked migrates account to newIDK, retaining the previous
// current key in History and updating both indexes. Caller must hold e.mu.
func (e *Engine) applyRotationLocked(account *Account, newIDK ed25519.PublicKey, now time.Time) {
	oldKey := cloneKey(account.IDK)
	account.History = append(account.History, oldKey)
	delete(e.idIndex, keyToken(oldKey))
	account.IDK = cloneKey(newIDK)
	e.idIndex[keyToken(account.IDK)] = account.ID
	e.prevIndex[keyToken(oldKey)] = account.ID
	e.prevIndex[keyToken(account.IDK)] = account.ID
	account.UpdatedAt = now
}
