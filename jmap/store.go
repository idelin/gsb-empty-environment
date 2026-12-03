package jmap

import (
	"encoding/json"
	"fmt"
	"strconv"
	"strings"
	"sync"
)

// Op is the kind of record mutation recorded in the account history.
type Op string

const (
	OpCreate  Op = "create"
	OpUpdate  Op = "update"
	OpDestroy Op = "destroy"
)

// ChangeEvent is one ordered mutation at a monotonic account version.
type ChangeEvent struct {
	AccountID string `json:"accountId"`
	Type      string `json:"type"`
	Seq       uint64 `json:"seq"`
	Op        Op     `json:"op"`
	ID        string `json:"id"`
}

// Record is a decoded JSON object with an immutable server-side id key.
type Record map[string]any

func (r Record) ID() string {
	if r == nil {
		return ""
	}
	id, _ := r["id"].(string)
	return id
}

// StoreOption configures an in-memory Store.
type StoreOption func(*Store)

// WithHistoryDepth sets the maximum number of account-wide change events kept
// in the finite rolling window. Values below one use the default depth.
func WithHistoryDepth(depth int) StoreOption {
	return func(store *Store) {
		store.historyDepth = depth
	}
}

// Store is a concurrency-safe in-memory multi-account record store and
// rolling change journal.
type Store struct {
	mu           sync.RWMutex
	historyDepth int
	accounts     map[string]*accountState
	idCounter    uint64
}

type accountState struct {
	version      uint64
	records      map[string]map[string]Record
	history      []ChangeEvent
	queryCursors map[string]*QuerySnapshot
	cursorSeq    uint64
}

func NewStore(options ...StoreOption) *Store {
	store := &Store{
		historyDepth: 128,
		accounts:     make(map[string]*accountState),
	}
	for _, option := range options {
		option(store)
	}
	if store.historyDepth < 1 {
		store.historyDepth = 128
	}
	return store
}

func (s *Store) ensureAccountLocked(accountID string) *accountState {
	account, exists := s.accounts[accountID]
	if !exists {
		account = &accountState{
			records:      make(map[string]map[string]Record),
			queryCursors: make(map[string]*QuerySnapshot),
		}
		s.accounts[accountID] = account
	}
	if account.records == nil {
		account.records = make(map[string]map[string]Record)
	}
	if account.queryCursors == nil {
		account.queryCursors = make(map[string]*QuerySnapshot)
	}
	return account
}

// Apply records one mutation and advances the account's monotonic version.
// For OpUpdate, data is merged into the existing record.
func (s *Store) Apply(accountID, dataType string, operation Op, id string, data Record) (ChangeEvent, error) {
	if accountID == "" {
		return ChangeEvent{}, NewProtocolError(ErrorInvalidArguments, "accountId is required")
	}
	if dataType == "" {
		return ChangeEvent{}, NewProtocolError(ErrorInvalidArguments, "record type is required")
	}
	switch operation {
	case OpCreate, OpUpdate, OpDestroy:
	default:
		return ChangeEvent{}, NewProtocolError(ErrorInvalidArguments, "unknown operation %q", operation)
	}

	s.mu.Lock()
	defer s.mu.Unlock()

	account := s.ensureAccountLocked(accountID)
	if account.records[dataType] == nil {
		account.records[dataType] = make(map[string]Record)
	}
	typeRecords := account.records[dataType]

	normalized := Record{}
	if data != nil {
		raw, err := json.Marshal(data)
		if err != nil {
			return ChangeEvent{}, fmt.Errorf("encode record: %w", err)
		}
		if err := json.Unmarshal(raw, &normalized); err != nil {
			return ChangeEvent{}, fmt.Errorf("normalize record: %w", err)
		}
	}

	if id == "" {
		if suppliedID, ok := normalized["id"].(string); ok && suppliedID != "" {
			id = suppliedID
		} else {
			s.idCounter++
			id = fmt.Sprintf("server-id-%d", s.idCounter)
		}
	}
	normalized["id"] = id

	switch operation {
	case OpCreate:
		if _, exists := typeRecords[id]; exists {
			return ChangeEvent{}, NewProtocolError(ErrorInvalidArguments, "record %q already exists", id)
		}
		typeRecords[id] = normalized
	case OpUpdate:
		current, exists := typeRecords[id]
		if !exists {
			return ChangeEvent{}, NewProtocolError(ErrorNotFound, "record %q does not exist", id)
		}
		for key, value := range normalized {
			if key == "id" {
				continue
			}
			current[key] = value
		}
	case OpDestroy:
		if _, exists := typeRecords[id]; !exists {
			return ChangeEvent{}, NewProtocolError(ErrorNotFound, "record %q does not exist", id)
		}
		delete(typeRecords, id)
	}

	account.version++
	event := ChangeEvent{
		AccountID: accountID,
		Type:      dataType,
		Seq:       account.version,
		Op:        operation,
		ID:        id,
	}
	account.history = append(account.history, event)
	if len(account.history) > s.historyDepth {
		trimmed := make([]ChangeEvent, s.historyDepth)
		start := len(account.history) - s.historyDepth
		copy(trimmed, account.history[start:])
		account.history = trimmed
	}

	return event, nil
}

// GetRecord returns a defensive JSON-normalized copy of one record.
func (s *Store) GetRecord(accountID, dataType, id string) (Record, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()

	account, exists := s.accounts[accountID]
	if !exists {
		return nil, NewProtocolError(ErrorAccountNotFound, "account %q not found", accountID)
	}
	record, exists := account.records[dataType][id]
	if !exists {
		return nil, NewProtocolError(ErrorNotFound, "record %q not found in %s", id, dataType)
	}

	raw, err := json.Marshal(record)
	if err != nil {
		return nil, err
	}
	clone := Record{}
	if err := json.Unmarshal(raw, &clone); err != nil {
		return nil, err
	}
	return clone, nil
}

// CurrentState returns the numeric monotonic state for an existing account.
func (s *Store) CurrentState(accountID string) (string, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	account, exists := s.accounts[accountID]
	if !exists {
		return "", NewProtocolError(ErrorAccountNotFound, "account %q not found", accountID)
	}
	return EncodeState(account.version), nil
}

// StateOrZero returns the current state or "0" for an account not created yet.
func (s *Store) StateOrZero(accountID string) string {
	s.mu.RLock()
	defer s.mu.RUnlock()
	account, exists := s.accounts[accountID]
	if !exists {
		return EncodeState(0)
	}
	return EncodeState(account.version)
}

// EncodeState encodes a monotonic version as an opaque JMAP state string.
func EncodeState(version uint64) string {
	return strconv.FormatUint(version, 10)
}

// DecodeState decodes the numeric state tokens produced by this package.
// An empty state means version zero.
func DecodeState(state string) (uint64, error) {
	trimmed := strings.TrimSpace(state)
	if trimmed == "" {
		return 0, nil
	}
	version, err := strconv.ParseUint(trimmed, 10, 64)
	if err != nil {
		return 0, fmt.Errorf("state %q is not a numeric cursor", state)
	}
	return version, nil
}

// Engine is the synchronization façade over a Store.
type Engine struct {
	Store *Store
}

func NewEngine(options ...StoreOption) *Engine {
	return &Engine{Store: NewStore(options...)}
}

func (e *Engine) Apply(accountID, dataType string, operation Op, id string, data Record) (ChangeEvent, error) {
	return e.Store.Apply(accountID, dataType, operation, id, data)
}

func (e *Engine) CurrentState(accountID string) (string, error) {
	return e.Store.CurrentState(accountID)
}
