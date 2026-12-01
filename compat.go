package txengine

import "time"

// Common alternative names for the three column families.
const (
	DataCF  = CFData
	LockCF  = CFLock
	WriteCF = CFWrite
)

// Transaction is an alias for Txn.
type Transaction = Txn

// TimestampOracle is an alias for TSO.
type TimestampOracle = TSO

// MemoryStorage is an alias for MemoryStore.
type MemoryStorage = MemoryStore

// NewStore creates a sharded in-memory store.
func NewStore(shardCount int) *MemoryStore { return NewMemoryStore(shardCount) }

// GetTS returns the next timestamp.
func (t *TSO) GetTS() uint64 { return t.Next() }

// Alloc is an alias for Next.
func (t *TSO) Alloc() uint64 { return t.Next() }

// Read is an alias for Txn.Get.
func (t *Txn) Read(key string) ([]byte, bool, error) { return t.Get(key) }

// Write is an alias for Txn.Set.
func (t *Txn) Write(key string, value []byte) error { return t.Set(key, value) }

// PrewriteAsync enables async commit and performs prewrite.
func (t *Txn) PrewriteAsync(primary ...string) error {
	t.SetAsyncCommit(true)
	return t.Prewrite(primary...)
}

// ResolveLocks is an alias for ResolveAllLocks.
func (e *Engine) ResolveLocks() (int, error) { return e.ResolveAllLocks() }

// SetFaultHook installs or clears a fault-injection hook.
func (e *Engine) SetFaultHook(hook FaultHook) { e.faultHook = hook }

// SetLockWait updates the lock wait duration.  Zero fails immediately.
func (e *Engine) SetLockWait(wait time.Duration) {
	if wait < 0 {
		wait = 0
	}
	e.lockWait = wait
}
