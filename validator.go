package gdoi

import (
	"crypto/ecdsa"
	"encoding/hex"
	"errors"
	"strconv"
	"strings"
	"sync"
	"time"
)

// ValidatorConfig configures a member-side GDOI validator.
type ValidatorConfig struct {
	TrustedGCKS   *ecdsa.PublicKey
	Policy        Policy
	Now           func() time.Time
	BootstrapKEKs map[string]*KeyEncryptionKey
}

type groupState struct {
	id     GroupID
	replay replayState
	kek    *KeyEncryptionKey
	teks   map[uint32]*InstalledTEK
}

func (g *groupState) clone() *groupState {
	cp := &groupState{
		id:     GroupID{Type: g.id.Type, Data: append([]byte(nil), g.id.Data...)},
		replay: g.replay.clone(),
		teks:   make(map[uint32]*InstalledTEK, len(g.teks)),
	}
	if g.kek != nil {
		cp.kek = cloneKEK(g.kek)
	}
	for spi, tek := range g.teks {
		cp.teks[spi] = cloneTEK(tek)
	}
	return cp
}

func cloneKEK(k *KeyEncryptionKey) *KeyEncryptionKey {
	if k == nil {
		return nil
	}
	return &KeyEncryptionKey{
		SPI:           append([]byte(nil), k.SPI...),
		EncryptionKey: append([]byte(nil), k.EncryptionKey...),
		IntegrityKey:  append([]byte(nil), k.IntegrityKey...),
		Lifetime:      k.Lifetime,
		ExpiresAt:     k.ExpiresAt,
	}
}

func cloneTEK(t *InstalledTEK) *InstalledTEK {
	if t == nil {
		return nil
	}
	return &InstalledTEK{
		GroupID:       GroupID{Type: t.GroupID.Type, Data: append([]byte(nil), t.GroupID.Data...)},
		SPI:           t.SPI,
		TransformID:   t.TransformID,
		KeyBits:       t.KeyBits,
		AuthAlgorithm: t.AuthAlgorithm,
		Lifetime:      t.Lifetime,
		ExpiresAt:     t.ExpiresAt,
		EncryptionKey: append([]byte(nil), t.EncryptionKey...),
		IntegrityKey:  append([]byte(nil), t.IntegrityKey...),
		SourceAuthKey: append([]byte(nil), t.SourceAuthKey...),
	}
}

// Validator owns per-group replay cursors, the current KEK, and installed TEK
// entries. All mutation is serialized. A failed message never changes state.
type Validator struct {
	mu     sync.RWMutex
	pub    *ecdsa.PublicKey
	policy Policy
	now    func() time.Time
	groups map[string]*groupState
}

// NewValidator constructs a validator. The trusted key must be ECDSA-P256.
func NewValidator(cfg ValidatorConfig) (*Validator, error) {
	if cfg.TrustedGCKS == nil {
		return nil, wrap(ErrUnsupported, "trusted GCKS public key is required")
	}
	if cfg.TrustedGCKS.Curve == nil || cfg.TrustedGCKS.Curve.Params().Name != "P-256" {
		return nil, wrap(ErrUnsupported, "trusted GCKS key is not ECDSA-P256")
	}
	now := cfg.Now
	if now == nil {
		now = time.Now
	}
	v := &Validator{
		pub:    cfg.TrustedGCKS,
		policy: cfg.Policy.normalized(),
		now:    now,
		groups: make(map[string]*groupState),
	}
	for key, kek := range cfg.BootstrapKEKs {
		if kek == nil {
			continue
		}
		var group GroupID
		group, err := groupIDFromMapKey(key)
		if err != nil {
			return nil, err
		}
		v.groups[group.Key()] = &groupState{
			id:   group,
			kek:  cloneKEK(kek),
			teks: make(map[uint32]*InstalledTEK),
		}
	}
	return v, nil
}

// New is a short constructor alias.
func New(trusted *ecdsa.PublicKey, policy Policy) (*Validator, error) {
	return NewValidator(ValidatorConfig{TrustedGCKS: trusted, Policy: policy})
}

func groupIDFromMapKey(key string) (GroupID, error) {
	// Accept only the canonical form emitted by GroupID.Key. The map form is a
	// convenience for callers that do not want to build GroupID values.
	parts := strings.SplitN(key, ":", 2)
	if len(parts) != 2 {
		return GroupID{}, wrap(ErrMalformed, "bootstrap group key %q", key)
	}
	typValue, err := strconv.ParseUint(parts[0], 10, 8)
	if err != nil {
		return GroupID{}, wrap(ErrMalformed, "bootstrap group key %q", key)
	}
	decoded, err := hex.DecodeString(parts[1])
	if err != nil {
		return GroupID{}, wrap(ErrMalformed, "bootstrap group key %q", key)
	}
	return GroupID{Type: uint8(typValue), Data: decoded}, nil
}

// BootstrapGroup installs an out-of-band current KEK for a group. It is useful
// when the pull response only carries TEKs and the rekey KEK is provisioned by
// device policy.
func (v *Validator) BootstrapGroup(group GroupID, kek *KeyEncryptionKey) error {
	if kek == nil || len(kek.EncryptionKey) == 0 {
		return wrap(ErrKEKUnavailable, "bootstrap KEK has no encryption key")
	}
	v.mu.Lock()
	defer v.mu.Unlock()
	st := v.groups[group.Key()]
	if st == nil {
		st = &groupState{id: group, teks: make(map[uint32]*InstalledTEK)}
		v.groups[group.Key()] = st
	}
	st.kek = cloneKEK(kek)
	return nil
}

// PullResult reports the state committed by a pull response.
type PullResult struct {
	GroupID    GroupID
	Sequence   uint32
	Installed  []*InstalledTEK
	KEKUpdated bool
}

// PushResult reports the state committed by a push message.
type PushResult struct {
	GroupID    GroupID
	Sequence   uint32
	Installed  []*InstalledTEK
	KEKUpdated bool
}

// ProcessPull verifies, admits, and atomically installs a pull response.
func (v *Validator) ProcessPull(msg *PullMessage) (*PullResult, error) {
	return v.ProcessPullAt(msg, v.now())
}

// ProcessPullBytes parses and processes a pull response.
func (v *Validator) ProcessPullBytes(data []byte) (*PullResult, error) {
	msg, err := ParseGroupKeyPull(data)
	if err != nil {
		return nil, err
	}
	return v.ProcessPull(msg)
}

// ProcessPullAt is the deterministic-clock form of ProcessPull.
func (v *Validator) ProcessPullAt(msg *PullMessage, now time.Time) (*PullResult, error) {
	if msg == nil {
		return nil, wrap(ErrMalformed, "nil pull message")
	}
	if msg.ID == nil || len(msg.ID.Data) == 0 {
		return nil, wrap(ErrGroupMismatch, "pull response has no Group ID")
	}
	if msg.SEQ == nil {
		return nil, wrap(ErrSequence, "pull response has no SEQ cursor")
	}
	group := msg.ID.GroupID()
	if err := v.verifyMessageSIG(msg.SIG, msg.SignedBytes, v.policy.RequirePullSignature); err != nil {
		return nil, err
	}
	if msg.KD == nil {
		return nil, wrap(ErrMalformed, "pull response has no KD")
	}
	if msg.KD.Encrypted {
		return nil, wrap(ErrUnsupported, "unprotected pull cannot decrypt a KD envelope without a KEK")
	}
	if msg.SAKEK != nil && v.policy.EnforceSAIDs &&
		!msg.SAKEK.Destination.EqualGroup(group) && len(msg.SAKEK.Destination.Data) > 0 {
		return nil, wrap(ErrGroupMismatch, "SA KEK destination does not match group")
	}
	if len(msg.SATEKs) == 0 && len(msg.KD.Packets) == 0 {
		return nil, wrap(ErrPolicy, "pull response contains no SAs")
	}
	update, err := stageKeys(group, msg.SATEKs, msg.SAKEK, msg.KD, v.policy, now)
	if err != nil {
		return nil, err
	}
	if len(update.TEKs) > 0 {
		// stageKeys already applied policy; enforce IDs here for pull as well.
		for i, tek := range msg.SATEKs {
			if v.policy.EnforceSAIDs && len(tek.Destination.Data) > 0 && !tek.Destination.EqualGroup(group) {
				return nil, wrap(ErrGroupMismatch, "SA TEK %d destination does not match group", i)
			}
		}
	}

	v.mu.Lock()
	defer v.mu.Unlock()
	st := v.groups[group.Key()]
	if st == nil {
		st = &groupState{id: group, teks: make(map[uint32]*InstalledTEK)}
	}
	next := st.clone()
	if err := next.replay.acceptPull(msg.SEQ.Number, v.policy.ReplayWindow); err != nil {
		return nil, err
	}
	for _, tek := range update.TEKs {
		if _, exists := next.teks[tek.SPI]; exists {
			return nil, wrap(ErrSPIConflict, "TEK SPI %08x already exists in group %s", tek.SPI, group)
		}
	}
	if update.KEK != nil {
		next.kek = update.KEK
	}
	for _, tek := range update.TEKs {
		next.teks[tek.SPI] = tek
	}
	v.groups[group.Key()] = next
	result := &PullResult{GroupID: group, Sequence: msg.SEQ.Number, KEKUpdated: update.KEK != nil}
	for _, tek := range update.TEKs {
		result.Installed = append(result.Installed, cloneTEK(tek))
	}
	return result, nil
}

// ProcessPush verifies, admits, and atomically installs a push message.
func (v *Validator) ProcessPush(msg *PushMessage) (*PushResult, error) {
	return v.ProcessPushAt(msg, v.now())
}

// ApplyPush is an alias for ProcessPush.
func (v *Validator) ApplyPush(msg *PushMessage) (*PushResult, error) {
	return v.ProcessPush(msg)
}

// ValidatePush is an alias for ProcessPush; successful validation commits the
// sequence cursor and TEK entries as one critical section.
func (v *Validator) ValidatePush(msg *PushMessage) (*PushResult, error) {
	return v.ProcessPush(msg)
}

// ProcessPushBytes parses and processes a push message.
func (v *Validator) ProcessPushBytes(data []byte) (*PushResult, error) {
	msg, err := ParseGroupKeyPush(data)
	if err != nil {
		return nil, err
	}
	return v.ProcessPush(msg)
}

// ProcessPushAt is the deterministic-clock form of ProcessPush.
func (v *Validator) ProcessPushAt(msg *PushMessage, now time.Time) (*PushResult, error) {
	if msg == nil {
		return nil, wrap(ErrMalformed, "nil push message")
	}
	if msg.ID == nil || len(msg.ID.Data) == 0 {
		return nil, wrap(ErrGroupMismatch, "push message has no Group ID")
	}
	if msg.SEQ == nil {
		return nil, wrap(ErrMalformed, "push message has no SEQ")
	}
	if msg.SIG == nil {
		return nil, wrap(ErrBadSignature, "push message has no SIG")
	}
	group := msg.ID.GroupID()

	// Signature verification is deliberately the first cryptographic step.
	if err := v.verifyMessageSIG(msg.SIG, msg.SignedBytes, true); err != nil {
		return nil, err
	}

	v.mu.RLock()
	st := v.groups[group.Key()]
	if st == nil {
		v.mu.RUnlock()
		return nil, wrap(ErrGroupMismatch, "group %s is not provisioned", group)
	}
	kek := cloneKEK(st.kek)
	v.mu.RUnlock()
	if kek == nil || len(kek.EncryptionKey) == 0 {
		return nil, wrap(ErrKEKUnavailable, "no current KEK for group %s", group)
	}
	if !kek.ExpiresAt.IsZero() && !now.Before(kek.ExpiresAt) {
		return nil, wrap(ErrExpiredKEK, "current KEK expired at %s", kek.ExpiresAt.UTC().Format(time.RFC3339))
	}

	kd := msg.KD
	if kd == nil {
		return nil, wrap(ErrMalformed, "push message has no KD")
	}
	if msg.Hash != nil {
		if err := verifySymmetricTag(kek, msg.RAW[:msg.HashOffset], msg.Hash); err != nil {
			if errors.Is(err, ErrKEKUnavailable) {
				return nil, wrap(ErrIntegrity, "cannot verify HASH without current KEK")
			}
			return nil, wrap(ErrIntegrity, "HMAC-SHA-256 check failed")
		}
	}
	if kd.Encrypted {
		plain, err := DecryptKD(kd, kek)
		if err != nil {
			return nil, err
		}
		kd = plain
	} else if msg.Hash == nil && !v.policy.SkipSymmetricIntegrity {
		return nil, wrap(ErrIntegrity, "push has neither HASH nor an authenticated KD")
	}

	update, err := stageKeys(group, msg.SATEKs, msg.SAKEK, kd, v.policy, now)
	if err != nil {
		return nil, err
	}
	if len(update.TEKs) == 0 {
		return nil, wrap(ErrPolicy, "push installs no TEK")
	}
	for _, tek := range update.TEKs {
		if v.policy.EnforceSAIDs && len(tek.GroupID.Data) == 0 {
			return nil, wrap(ErrGroupMismatch, "installed TEK has no group identity")
		}
	}
	if msg.SAKEK != nil && v.policy.EnforceSAIDs &&
		!msg.SAKEK.Destination.EqualGroup(group) && len(msg.SAKEK.Destination.Data) > 0 {
		return nil, wrap(ErrGroupMismatch, "SA KEK destination does not match group")
	}

	// Recheck and commit under the exclusive lock. This closes the race between
	// the verification snapshot and installation and makes SEQ, KEK, SPI, and
	// key material one atomic state transition.
	v.mu.Lock()
	defer v.mu.Unlock()
	current := v.groups[group.Key()]
	if current == nil {
		return nil, wrap(ErrGroupMismatch, "group %s disappeared", group)
	}
	if st.kek != nil && current.kek == nil {
		return nil, wrap(ErrKEKUnavailable, "current KEK changed during verification")
	}
	if st.kek != nil && current.kek != nil &&
		(!equalBytes(st.kek.SPI, current.kek.SPI) ||
			!equalBytes(st.kek.EncryptionKey, current.kek.EncryptionKey) ||
			!equalBytes(st.kek.IntegrityKey, current.kek.IntegrityKey)) {
		return nil, wrap(ErrKEKUnavailable, "current KEK changed during verification")
	}
	if current.kek != nil && !current.kek.ExpiresAt.IsZero() && !now.Before(current.kek.ExpiresAt) {
		return nil, wrap(ErrExpiredKEK, "current KEK expired")
	}
	next := current.clone()
	if err := next.replay.acceptPush(msg.SEQ.Number, v.policy.ReplayWindow); err != nil {
		return nil, err
	}
	for _, tek := range update.TEKs {
		if _, exists := next.teks[tek.SPI]; exists {
			return nil, wrap(ErrSPIConflict, "TEK SPI %08x already exists in group %s", tek.SPI, group)
		}
	}
	if update.KEK != nil && len(update.KEK.EncryptionKey) == 0 {
		return nil, wrap(ErrPolicy, "new KEK has no encryption key")
	}
	if update.KEK != nil {
		next.kek = cloneKEK(update.KEK)
	}
	for _, tek := range update.TEKs {
		next.teks[tek.SPI] = cloneTEK(tek)
	}
	v.groups[group.Key()] = next

	result := &PushResult{
		GroupID:    group,
		Sequence:   msg.SEQ.Number,
		KEKUpdated: update.KEK != nil,
	}
	for _, tek := range update.TEKs {
		result.Installed = append(result.Installed, cloneTEK(tek))
	}
	return result, nil
}

func (v *Validator) verifyMessageSIG(sig *SIGPayload, signed []byte, required bool) error {
	if sig == nil {
		if required {
			return wrap(ErrBadSignature, "required SIG payload is missing")
		}
		return nil
	}
	if err := verifyGROUPKEYSignature(v.pub, signed, sig.Data, sig.Type); err != nil {
		if v.policy.AllowUnprefixedSignatures {
			if legacyErr := verifySignatureNoPrefix(v.pub, signed, sig.Data, sig.Type); legacyErr == nil {
				return nil
			}
		}
		return err
	}
	return nil
}

// GroupSnapshot is an immutable view of one group's security state.
type GroupSnapshot struct {
	GroupID    GroupID
	HighestSEQ uint32
	KEK        *KeyEncryptionKey
	TEKs       map[uint32]*InstalledTEK
}

// Snapshot returns a copy of a group's replay cursor, current KEK, and TEKs.
func (v *Validator) Snapshot(group GroupID) (*GroupSnapshot, error) {
	v.mu.RLock()
	defer v.mu.RUnlock()
	st := v.groups[group.Key()]
	if st == nil {
		return nil, wrap(ErrGroupMismatch, "group %s is not provisioned", group)
	}
	out := &GroupSnapshot{
		GroupID:    GroupID{Type: st.id.Type, Data: append([]byte(nil), st.id.Data...)},
		HighestSEQ: st.replay.highest,
		KEK:        cloneKEK(st.kek),
		TEKs:       make(map[uint32]*InstalledTEK, len(st.teks)),
	}
	for spi, tek := range st.teks {
		out.TEKs[spi] = cloneTEK(tek)
	}
	return out, nil
}

// ReplayState returns the per-group anti-replay status.
func (v *Validator) ReplayState(group GroupID) (ReplayStatus, error) {
	v.mu.RLock()
	defer v.mu.RUnlock()
	st := v.groups[group.Key()]
	if st == nil {
		return ReplayStatus{}, wrap(ErrGroupMismatch, "group %s is not provisioned", group)
	}
	return replaySnapshot(st.id, st.replay, v.policy.ReplayWindow), nil
}
