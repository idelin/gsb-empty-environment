package txmsg

import (
	"errors"
	"sync"
	"testing"
)

// faultStore wraps MemoryStore and fails the first N matching appends, which
// lets tests exercise durable-write error paths without real disk failures.
type faultStore struct {
	*MemoryStore
	mu             sync.Mutex
	failTopic      string
	failRemaining  int
	appendMultiCnt int
}

var errInjectedFault = errors.New("injected storage fault")

func (f *faultStore) Append(topic string, partition int, records []Record) (int64, error) {
	f.mu.Lock()
	if topic == f.failTopic && f.failRemaining > 0 {
		f.failRemaining--
		f.mu.Unlock()
		return 0, errInjectedFault
	}
	f.mu.Unlock()
	return f.MemoryStore.Append(topic, partition, records)
}

func (f *faultStore) AppendMulti(entries []AppendEntry) error {
	f.mu.Lock()
	f.appendMultiCnt++
	matched := false
	for _, e := range entries {
		if e.Topic == f.failTopic {
			matched = true
		}
	}
	if matched && f.failRemaining > 0 {
		f.failRemaining--
		f.mu.Unlock()
		return errInjectedFault
	}
	f.mu.Unlock()
	return f.MemoryStore.AppendMulti(entries)
}

func newFaultStore(t *testing.T, failTopic string, failTimes int) *faultStore {
	t.Helper()
	base := newTestStore(t, map[string]int{
		testTopic:   1,
		HalfTopic:   1,
		StateTopic:  1,
		DLQTopic:    1,
		OffsetTopic: 1,
	})
	return &faultStore{MemoryStore: base, failTopic: failTopic, failRemaining: failTimes}
}
