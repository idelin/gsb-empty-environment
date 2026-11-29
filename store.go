package rpki

import (
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"math/big"
	"os"
	"path/filepath"
	"sync"
	"time"
)

// Sentinel errors for the anti-rollback / anti-freeze state machine.
var (
	ErrManifestExpired        = errors.New("rpki: manifest is expired (now after nextUpdate)")
	ErrManifestNumberRollback = errors.New("rpki: manifestNumber rollback attempt")
	ErrManifestNumberReplay   = errors.New("rpki: manifestNumber replay (equal to committed version)")
	ErrThisUpdateRegression   = errors.New("rpki: thisUpdate regressed relative to committed manifest")
)

// State is the committed manifest state for one AKI scope.
type State struct {
	// ManifestNumber is the highest accepted manifest number.
	ManifestNumber *big.Int `json:"-"`
	// ThisUpdate is the issuance time of the highest accepted manifest.
	ThisUpdate time.Time `json:"thisUpdate"`
	// UpdatedAt records when the state entry was committed.
	UpdatedAt time.Time `json:"updatedAt"`

	// Decimal transport representation of ManifestNumber.
	NumberDecimal string `json:"manifestNumber"`
}

// StateStore persists accepted manifest state keyed by AKI.
// Implementations must be safe for concurrent use.
type StateStore interface {
	// Get returns the committed state and whether it exists.
	Get(aki string) (State, bool, error)
	// Put commits a new state for the given AKI.
	Put(aki string, state State) error
}

// MemoryStore is an in-process StateStore guarded by a RWMutex.
type MemoryStore struct {
	mu     sync.RWMutex
	states map[string]State
}

// NewMemoryStore creates an empty in-memory state store.
func NewMemoryStore() *MemoryStore {
	return &MemoryStore{states: make(map[string]State)}
}

// Get implements StateStore.
func (s *MemoryStore) Get(aki string) (State, bool, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	state, ok := s.states[aki]
	return state, ok, nil
}

// Put implements StateStore.
func (s *MemoryStore) Put(aki string, state State) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.states[aki] = state
	return nil
}

// JSONFileStore persists the state map as one JSON document, using an
// atomic rename so concurrent repository processes never observe a partial
// file. All access is serialized by an internal mutex.
type JSONFileStore struct {
	path string
	mu   sync.Mutex
}

// NewJSONFileStore creates a file-backed store at path.
func NewJSONFileStore(path string) *JSONFileStore {
	return &JSONFileStore{path: path}
}

type jsonFileFormat struct {
	States map[string]State `json:"states"`
}

func (s *JSONFileStore) load() (map[string]State, error) {
	data, err := os.ReadFile(s.path)
	if errors.Is(err, os.ErrNotExist) {
		return map[string]State{}, nil
	}
	if err != nil {
		return nil, err
	}
	var doc jsonFileFormat
	if err := json.Unmarshal(data, &doc); err != nil {
		return nil, fmt.Errorf("rpki: malformed state file: %w", err)
	}
	if doc.States == nil {
		doc.States = map[string]State{}
	}
	for aki, state := range doc.States {
		if state.NumberDecimal != "" {
			number, ok := new(big.Int).SetString(state.NumberDecimal, 10)
			if !ok {
				return nil, fmt.Errorf("rpki: malformed manifestNumber in state file for AKI %s", aki)
			}
			state.ManifestNumber = number
			doc.States[aki] = state
		}
	}
	return doc.States, nil
}

// loadOrReset returns the stored states, treating an unreadable or corrupt
// state file as an empty map. Writes go through atomic replacement, so a
// corrupt file can only result from external damage and recovery means
// re-establishing state from incoming manifests.
func (s *JSONFileStore) loadOrReset() map[string]State {
	states, err := s.load()
	if err != nil {
		return map[string]State{}
	}
	return states
}

// Get implements StateStore.
func (s *JSONFileStore) Get(aki string) (State, bool, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	states, err := s.load()
	if err != nil {
		return State{}, false, err
	}
	state, ok := states[aki]
	return state, ok, nil
}

// Put implements StateStore.
func (s *JSONFileStore) Put(aki string, state State) error {
	s.mu.Lock()
	defer s.mu.Unlock()

	states := s.loadOrReset()
	state.NumberDecimal = state.ManifestNumber.String()
	states[aki] = state
	doc := jsonFileFormat{States: states}

	data, err := json.MarshalIndent(doc, "", "  ")
	if err != nil {
		return err
	}
	if err := os.MkdirAll(filepath.Dir(s.path), 0o755); err != nil {
		return err
	}
	tmp := s.path + ".tmp"
	if err := os.WriteFile(tmp, data, 0o644); err != nil {
		return err
	}
	return os.Rename(tmp, s.path)
}

// ValidatorOption customizes a Validator.
type ValidatorOption func(*Validator)

// WithClock overrides the reference clock (tests use this for expiry).
func WithClock(clock func() time.Time) ValidatorOption {
	return func(v *Validator) { v.now = clock }
}

// WithSkew sets the tolerance applied to expiry and certificate windows.
func WithSkew(skew time.Duration) ValidatorOption {
	return func(v *Validator) { v.skew = skew }
}

// Validator couples CMS/manifest verification with the per-AKI
// anti-rollback and anti-freeze state machine.
type Validator struct {
	store StateStore
	now   func() time.Time
	skew  time.Duration

	// locks serialize state-machine transitions per AKI so different
	// repositories can still progress concurrently.
	locksMu sync.Mutex
	locks   map[string]*sync.Mutex
}

// NewValidator builds a Validator over the given state store.
func NewValidator(store StateStore, opts ...ValidatorOption) *Validator {
	v := &Validator{
		store: store,
		now:   func() time.Time { return time.Now().UTC() },
		locks: make(map[string]*sync.Mutex),
	}
	for _, opt := range opts {
		opt(v)
	}
	return v
}

func (v *Validator) lockFor(aki string) *sync.Mutex {
	v.locksMu.Lock()
	defer v.locksMu.Unlock()
	mu, ok := v.locks[aki]
	if !ok {
		mu = &sync.Mutex{}
		v.locks[aki] = mu
	}
	return mu
}

// CheckOnly enforces expiry and anti-rollback rules without committing the
// manifest. It is useful for dry runs.
func (v *Validator) CheckOnly(m *Manifest, aki []byte) error {
	return v.check(m, aki)
}

// Accept validates the anti-rollback/anti-freeze rules and, on success,
// commits the new manifest state for the AKI scope.
func (v *Validator) Accept(m *Manifest, aki []byte) error {
	if err := v.check(m, aki); err != nil {
		return err
	}
	now := v.now().UTC()
	return v.store.Put(hex.EncodeToString(aki), State{
		ManifestNumber: new(big.Int).Set(m.ManifestNumber),
		ThisUpdate:     m.ThisUpdate,
		UpdatedAt:      now,
	})
}

func (v *Validator) check(m *Manifest, aki []byte) error {
	if len(aki) == 0 {
		return errors.New("rpki: empty AKI scope")
	}
	now := v.now().UTC()

	// Anti-freeze: reject manifests whose validity window has ended.
	if now.Add(-v.skew).After(m.NextUpdate) {
		return ErrManifestExpired
	}

	committed, exists, err := v.store.Get(hex.EncodeToString(aki))
	if err != nil {
		return err
	}
	if !exists {
		return nil
	}

	// Anti-rollback / anti-replay on the monotonic sequence number.
	switch cmp := m.ManifestNumber.Cmp(committed.ManifestNumber); {
	case cmp < 0:
		return fmt.Errorf("%w: got %s, committed %s",
			ErrManifestNumberRollback, m.ManifestNumber, committed.ManifestNumber)
	case cmp == 0:
		return fmt.Errorf("%w: %s already committed", ErrManifestNumberReplay, m.ManifestNumber)
	}

	// A larger sequence number may never carry an older thisUpdate.
	if m.ThisUpdate.Before(committed.ThisUpdate) {
		return fmt.Errorf("%w: got %s, committed %s",
			ErrThisUpdateRegression, m.ThisUpdate.Format(time.RFC3339), committed.ThisUpdate.Format(time.RFC3339))
	}
	return nil
}

// ValidateAndAccept is the one-call entry point for a repository sync
// service: parse the CMS object, verify the EE signature and certificate
// window, parse the manifest, run the state machine and commit.
func (v *Validator) ValidateAndAccept(rawCMS []byte, opts VerifyOptions) (*SignedObject, *Manifest, error) {
	obj, err := ParseSignedObject(rawCMS)
	if err != nil {
		return nil, nil, err
	}
	if opts.Now.IsZero() {
		opts.Now = v.now()
	}
	if err := obj.Verify(opts); err != nil {
		return nil, nil, err
	}
	manifest, err := ParseManifest(obj.EContent)
	if err != nil {
		return nil, nil, err
	}

	mu := v.lockFor(hex.EncodeToString(obj.AKI))
	mu.Lock()
	defer mu.Unlock()

	if err := v.Accept(manifest, obj.AKI); err != nil {
		return nil, nil, err
	}
	return obj, manifest, nil
}
