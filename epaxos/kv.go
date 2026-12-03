package epaxos

import "sync"

// KVStore is a deterministic in-memory key-value StateMachine for tests and
// small control-plane deployments.
type KVStore struct {
	mu           sync.RWMutex
	values       map[Key]string
	commandOrder []string
}

// NewKVStore creates an empty key-value store.
func NewKVStore() *KVStore {
	return &KVStore{values: make(map[Key]string)}
}

// ApplyCommand applies all writes in command order.
func (s *KVStore) ApplyCommand(command *Command) error {
	if command == nil {
		return nil
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.values == nil {
		s.values = make(map[Key]string)
	}
	for _, write := range command.Writes {
		s.values[write.Key] = write.Value
	}
	s.commandOrder = append(s.commandOrder, command.ID)
	return nil
}

// Get returns one key's value.
func (s *KVStore) Get(key Key) (string, bool) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	value, ok := s.values[key]
	return value, ok
}

// Snapshot returns a copy of the key-value state.
func (s *KVStore) Snapshot() map[Key]string {
	s.mu.RLock()
	defer s.mu.RUnlock()
	snapshot := make(map[Key]string, len(s.values))
	for key, value := range s.values {
		snapshot[key] = value
	}
	return snapshot
}

// History returns applied command IDs in state-machine order.
func (s *KVStore) History() []string {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return append([]string(nil), s.commandOrder...)
}
