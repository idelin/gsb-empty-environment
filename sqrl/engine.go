package sqrl

import (
	"crypto/ed25519"
	"crypto/rand"
	"errors"
	"sync"
	"time"
)

// Option configures an Engine.
type Option func(*Engine)

// WithSecret sets the HMAC-SHA256 server secret used to authenticate nut
// tokens. It must be kept secret and stable across restarts if nuts must
// survive them. When unset, a random 32-byte secret is generated per engine.
func WithSecret(secret []byte) Option {
	return func(e *Engine) {
		if len(secret) > 0 {
			e.secret = append([]byte(nil), secret...)
		}
	}
}

// WithNutTTL sets the validity window of freshly minted nuts.
func WithNutTTL(ttl time.Duration) Option {
	return func(e *Engine) {
		if ttl > 0 {
			e.nutTTL = ttl
		}
	}
}

// WithClock overrides the time source (tests).
func WithClock(now func() time.Time) Option {
	return func(e *Engine) {
		if now != nil {
			e.now = now
		}
	}
}

// Engine is the SQRL server authentication and account state machine. It is
// safe for concurrent use: all nut consumption and account mutations happen
// under a single mutex, making each nut's claim atomic.
type Engine struct {
	secret []byte
	nutTTL time.Duration
	now    func() time.Time

	mu       sync.Mutex
	nuts     map[string]*nutRecord
	accounts map[string]*Account
	// idIndex maps Base64url(current IDK) -> account ID.
	idIndex map[string]string
	// prevIndex maps Base64url(current or historical IDK) -> account ID.
	prevIndex map[string]string
}

// NewEngine creates an Engine with the default 5-minute nut TTL and a random
// MAC secret unless WithSecret is supplied.
func NewEngine(opts ...Option) *Engine {
	e := &Engine{
		nutTTL:    DefaultNutTTL,
		now:       time.Now,
		nuts:      make(map[string]*nutRecord),
		accounts:  make(map[string]*Account),
		idIndex:   make(map[string]string),
		prevIndex: make(map[string]string),
	}
	for _, opt := range opts {
		opt(e)
	}
	if len(e.secret) == 0 {
		secret := make([]byte, 32)
		if _, err := rand.Read(secret); err != nil {
			panic("sqrl: crypto/rand unavailable for nut MAC secret")
		}
		e.secret = secret
	}
	return e
}

// Request is one parsed SQRL client form submission. Every field carries the
// exact wire value (Base64url strings) received from the client.
type Request struct {
	// Client is the raw client form value: Base64url client transaction.
	Client string
	// Server is the raw server form value echoed by the client.
	Server string
	// IDS is the Base64url current-identity Ed25519 signature.
	IDS string
	// PIDS is the optional Base64url previous-identity signature.
	PIDS string
	// URS is the optional Base64url unlock-request signature.
	URS string
	// ClientIP is the observed request source IP used for nut IP binding.
	ClientIP string
}

// Session is the authenticated session grant produced by a successful ident.
type Session struct {
	AccountID    string
	IDK          ed25519.PublicKey
	IssuedAt     time.Time
	SQRLOnly     bool
	CPS          bool
	HardLock     bool
	SUKRequested bool
}

// Outcome is the result of processing one SQRL transaction.
type Outcome struct {
	// TIF is the final Transaction Information Flags bitmap.
	TIF TIF
	// Command is the parsed client command.
	Command Command
	// Authenticated is true only when an ident transaction established a
	// valid account session.
	Authenticated bool
	// Account is a snapshot of the targeted account after the transaction
	// (nil when no account could be resolved).
	Account *Account
	// Session is the granted session for a successful ident.
	Session *Session
	// Options is the parsed client opt bitmap.
	Options ClientOptions
	// ClientPayload is the parsed client transaction.
	ClientPayload *ClientPayload
	// Challenge is the next-hop challenge minted for the following
	// transaction (nil only for unrecoverable pre-nut parse failures).
	Challenge *Challenge
	// Server is the encoded response server transaction carrying TIF and the
	// next nut; this is the value a gateway returns as the server parameter.
	Server string
}

// Process validates and applies one SQRL submission.
//
// The presented nut (extracted from the echoed server ticket) is consumed
// exactly once and atomically; every transaction that reaches the nut layer
// also receives a fresh next-hop nut in Outcome.Server. Security rejections
// are returned as *RejectError wrapping a sentinel, while Outcome is still
// populated with the TIF bitmap and next-hop ticket.
func (e *Engine) Process(req Request) (*Outcome, error) {
	now := e.now()

	cp, err := ParseClientPayload(req.Client)
	if err != nil {
		return &Outcome{TIF: TIFClientFailure}, rejectError("parse_client", TIFClientFailure, err)
	}

	ticket, err := ParseServerTicket(req.Server)
	if err != nil {
		return &Outcome{TIF: TIFClientFailure, Command: cp.Command, Options: cp.Options, ClientPayload: cp},
			rejectError("parse_server", TIFClientFailure, err)
	}

	// The signing preimage is the exact original client+server wire bytes.
	signingBytes := SigningBytes(req.Client, req.Server)

	e.mu.Lock()
	defer e.mu.Unlock()

	// 1) Atomic one-time nut consumption (validates MAC, expiry, IP binding).
	if _, claimErr := e.claimNutLocked(ticket.Nut, req.ClientIP, now); claimErr != nil {
		tif := TIF(TIFCommandFailed)
		if errors.Is(claimErr, ErrInvalidNut) || errors.Is(claimErr, ErrNutNotFound) {
			tif = TIFClientFailure
		}
		challenge, server := e.issueNextLocked(req.ClientIP, now, tif)
		out := &Outcome{
			TIF:           tif,
			Command:       cp.Command,
			Options:       cp.Options,
			ClientPayload: cp,
			Challenge:     challenge,
			Server:        server,
		}
		return out, rejectError("nut", tif, claimErr)
	}

	// A valid claim that passed IP enforcement carries the IP-match flag.
	tif := TIFIPMatched

	// 2) IDS: strict Ed25519 verification with the payload idk over the
	//    original client+server bytes.
	idsSignature, err := DecodeSignature(req.IDS)
	if err != nil {
		return e.finishRejectLocked(now, req, cp, tif|TIFClientFailure, "ids_encoding", err, nil)
	}
	if !ed25519.Verify(cp.IDK, signingBytes, idsSignature) {
		return e.finishRejectLocked(now, req, cp, tif|TIFClientFailure, "ids_verify", ErrInvalidSignature, nil)
	}

	// 3) Optional PIDS for identity rotation: verify with the supplied pidk
	//    and prove the pidk is owned by a registered account (current or
	//    historical key).
	var rotationAccount *Account
	if len(cp.PIDK) > 0 {
		if req.PIDS == "" {
			return e.finishRejectLocked(now, req, cp, tif|TIFClientFailure, "pids_missing", ErrPIDSRequired, nil)
		}
		pidsSignature, err := DecodeSignature(req.PIDS)
		if err != nil {
			return e.finishRejectLocked(now, req, cp, tif|TIFClientFailure, "pids_encoding", err, nil)
		}
		if !ed25519.Verify(cp.PIDK, signingBytes, pidsSignature) {
			return e.finishRejectLocked(now, req, cp, tif|TIFClientFailure, "pids_verify", ErrInvalidPIDS, nil)
		}
		rotationAccount = e.previousAccountLocked(cp.PIDK)
		if rotationAccount == nil {
			return e.finishRejectLocked(now, req, cp, tif|TIFCommandFailed, "pidk_ownership", ErrPreviousIdentity, nil)
		}
		if rotationAccount.Status == StatusRemoved {
			return e.finishRejectLocked(now, req, cp, tif|TIFCommandFailed, "account_removed", ErrAccountRemoved, rotationAccount)
		}
	}

	// 4) Command state machine.
	switch cp.Command {
	case CmdQuery:
		return e.handleQueryLocked(now, req, cp, tif)

	case CmdIdent:
		return e.handleIdentLocked(now, req, cp, tif, rotationAccount)

	case CmdDisable:
		return e.handleDisableLocked(now, req, cp, tif)

	case CmdEnable:
		return e.handleEnableLocked(now, req, cp, tif)

	case CmdRemove:
		return e.handleRemoveLocked(now, req, cp, tif)

	default:
		// ParseClientPayload already rejects unknown commands; this is a
		// defensive unreachable branch.
		return e.finishRejectLocked(now, req, cp, tif|TIFClientFailure, "unknown_command", ErrUnknownCommand, nil)
	}
}

func (e *Engine) handleQueryLocked(now time.Time, req Request, cp *ClientPayload, tif TIF) (*Outcome, error) {
	account := e.currentAccountLocked(cp.IDK)
	if account == nil {
		if retired := e.previousAccountLocked(cp.IDK); retired != nil {
			return e.finishRejectLocked(now, req, cp, tif|TIFCommandFailed, "identity_retired", ErrIdentityRetired, retired)
		}
		// Query for an unknown identity is an informational probe: no ID match.
		return e.finishSuccessLocked(now, req, cp, tif, nil, false, nil)
	}
	tif |= TIFIDMatch
	if account.Status == StatusDisabled {
		tif |= TIFSQRLDisabled
	}
	if account.Status == StatusRemoved {
		return e.finishRejectLocked(now, req, cp, tif|TIFCommandFailed, "account_removed", ErrAccountRemoved, account)
	}
	return e.finishSuccessLocked(now, req, cp, tif, account, false, nil)
}

func (e *Engine) handleIdentLocked(now time.Time, req Request, cp *ClientPayload, tif TIF, rotationAccount *Account) (*Outcome, error) {
	// Key rotation migration: ids was verified against the new idk and pids
	// against a pidk proven to belong to rotationAccount.
	if rotationAccount != nil {
		if keysEqual(cp.IDK, rotationAccount.IDK) {
			return e.finishRejectLocked(now, req, cp, tif|TIFCommandFailed, "rotation_same_key", ErrRotationSameKey, rotationAccount)
		}
		if occupant := e.currentAccountLocked(cp.IDK); occupant != nil && occupant.ID != rotationAccount.ID {
			return e.finishRejectLocked(now, req, cp, tif|TIFCommandFailed, "idk_conflict", ErrIDKConflict, occupant)
		}
		// The target key must not be a retired/historical key owned by a
		// different account either; reusing it would corrupt ownership indexes.
		if ownerID := e.prevIndex[keyToken(cp.IDK)]; ownerID != "" && ownerID != rotationAccount.ID {
			occupant := e.accounts[ownerID]
			return e.finishRejectLocked(now, req, cp, tif|TIFCommandFailed, "idk_conflict_history", ErrIDKConflict, occupant)
		}
		e.applyRotationLocked(rotationAccount, cp.IDK, now)
		tif |= TIFPreviousIDMatch
		session := e.newSessionLocked(rotationAccount, cp, now)
		return e.finishSuccessLocked(now, req, cp, tif, rotationAccount, true, session)
	}

	account := e.currentAccountLocked(cp.IDK)
	if account == nil {
		// A rotated-away historical key must never be silently re-enrolled as
		// a fresh account.
		if retired := e.previousAccountLocked(cp.IDK); retired != nil {
			return e.finishRejectLocked(now, req, cp, tif|TIFCommandFailed, "identity_retired", ErrIdentityRetired, retired)
		}
		// First-contact enrollment: the valid ids proves possession of idk;
		// an accompanying vuk is adopted as the unlock anchor.
		account = e.enrollLocked(cp.IDK, cp.VUK, now)
		tif |= TIFIDMatch
		session := e.newSessionLocked(account, cp, now)
		return e.finishSuccessLocked(now, req, cp, tif, account, true, session)
	}

	switch account.Status {
	case StatusRemoved:
		return e.finishRejectLocked(now, req, cp, tif|TIFIDMatch|TIFCommandFailed, "account_removed", ErrAccountRemoved, account)
	case StatusDisabled:
		return e.finishRejectLocked(now, req, cp,
			tif|TIFIDMatch|TIFSQRLDisabled|TIFCommandFailed,
			"account_disabled", ErrAccountDisabled, account)
	case StatusActive:
		// Bootstrap a missing VUK from a verified first-time client payload.
		if len(account.VUK) == 0 && len(cp.VUK) == ed25519.PublicKeySize {
			account.VUK = cloneKey(cp.VUK)
			account.UpdatedAt = now
		}
		tif |= TIFIDMatch
		session := e.newSessionLocked(account, cp, now)
		return e.finishSuccessLocked(now, req, cp, tif, account, true, session)
	default:
		return e.finishRejectLocked(now, req, cp, tif|TIFCommandFailed, "bad_status", ErrAccountState, account)
	}
}

func (e *Engine) handleDisableLocked(now time.Time, req Request, cp *ClientPayload, tif TIF) (*Outcome, error) {
	account := e.currentAccountLocked(cp.IDK)
	if account == nil {
		return e.finishRejectLocked(now, req, cp, tif|TIFCommandFailed, "unknown_identity", ErrUnknownIdentity, nil)
	}
	if account.Status == StatusRemoved {
		return e.finishRejectLocked(now, req, cp, tif|TIFIDMatch|TIFCommandFailed, "account_removed", ErrAccountRemoved, account)
	}
	// Disable is the emergency stop: identity signature alone authorizes it.
	account.Status = StatusDisabled
	account.UpdatedAt = now
	tif |= TIFIDMatch | TIFSQRLDisabled
	return e.finishSuccessLocked(now, req, cp, tif, account, false, nil)
}

func (e *Engine) handleEnableLocked(now time.Time, req Request, cp *ClientPayload, tif TIF) (*Outcome, error) {
	return e.applyUnlockLocked(now, req, cp, tif, StatusActive, "enable")
}

func (e *Engine) handleRemoveLocked(now time.Time, req Request, cp *ClientPayload, tif TIF) (*Outcome, error) {
	return e.applyUnlockLocked(now, req, cp, tif, StatusRemoved, "remove")
}

// applyUnlockLocked enforces the sensitive unlock policy shared by enable and
// remove: a URS must be present and verify against the account's *registered*
// VUK (never the vuk carried in the current payload).
func (e *Engine) applyUnlockLocked(now time.Time, req Request, cp *ClientPayload, tif TIF, target AccountStatus, op string) (*Outcome, error) {
	account := e.currentAccountLocked(cp.IDK)
	if account == nil {
		return e.finishRejectLocked(now, req, cp, tif|TIFCommandFailed, "unknown_identity", ErrUnknownIdentity, nil)
	}
	if account.Status == StatusRemoved && target == StatusActive {
		return e.finishRejectLocked(now, req, cp, tif|TIFIDMatch|TIFCommandFailed, "account_removed", ErrAccountRemoved, account)
	}

	if req.URS == "" {
		return e.finishRejectLocked(now, req, cp, tif|TIFCommandFailed, op+"_urs_missing", ErrURSMissing, account)
	}
	if len(account.VUK) != ed25519.PublicKeySize {
		return e.finishRejectLocked(now, req, cp, tif|TIFCommandFailed, op+"_vuk_missing", ErrVUKNotRegistered, account)
	}
	ursSignature, err := DecodeSignature(req.URS)
	if err != nil {
		return e.finishRejectLocked(now, req, cp, tif|TIFClientFailure, op+"_urs_encoding", err, account)
	}
	// The URS signs the same original client+server bytes as ids/pids. The
	// verification key is the server-registered VUK, so an attacker supplying
	// their own vuk in the payload cannot authorize the operation.
	if !ed25519.Verify(account.VUK, SigningBytes(req.Client, req.Server), ursSignature) {
		return e.finishRejectLocked(now, req, cp, tif|TIFClientFailure, op+"_urs_verify", ErrInvalidURS, account)
	}

	account.Status = target
	account.UpdatedAt = now
	tif |= TIFIDMatch
	// On enable the disabled bit is naturally clear; on remove the account is
	// tombstoned but the identity match bit remains informative.
	return e.finishSuccessLocked(now, req, cp, tif, account, false, nil)
}

func (e *Engine) newSessionLocked(account *Account, cp *ClientPayload, now time.Time) *Session {
	return &Session{
		AccountID:    account.ID,
		IDK:          cloneKey(account.IDK),
		IssuedAt:     now,
		SQRLOnly:     cp.Options.SQRLOnly,
		CPS:          cp.Options.CPS,
		HardLock:     cp.Options.HardLock,
		SUKRequested: cp.Options.SUK,
	}
}

// finishSuccessLocked mints the next-hop nut and builds a success Outcome.
// Caller must hold e.mu.
func (e *Engine) finishSuccessLocked(now time.Time, req Request, cp *ClientPayload, tif TIF, account *Account, authenticated bool, session *Session) (*Outcome, error) {
	challenge, server := e.issueNextLocked(req.ClientIP, now, tif)
	return &Outcome{
		TIF:           tif,
		Command:       cp.Command,
		Authenticated: authenticated,
		Account:       account.Clone(),
		Session:       session,
		Options:       cp.Options,
		ClientPayload: cp,
		Challenge:     challenge,
		Server:        server,
	}, nil
}

// finishRejectLocked mints the next-hop nut and builds a rejection Outcome with
// the classified RejectError. Caller must hold e.mu.
func (e *Engine) finishRejectLocked(now time.Time, req Request, cp *ClientPayload, tif TIF, code string, sentinel error, account *Account) (*Outcome, error) {
	challenge, server := e.issueNextLocked(req.ClientIP, now, tif)
	return &Outcome{
		TIF:           tif,
		Command:       cp.Command,
		Account:       account.Clone(),
		Options:       cp.Options,
		ClientPayload: cp,
		Challenge:     challenge,
		Server:        server,
	}, rejectError(code, tif, sentinel)
}
