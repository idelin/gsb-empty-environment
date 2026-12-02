package mvcc

import (
	"hash/fnv"
	"sort"
	"strconv"
	"sync/atomic"
	"time"

	"prescreen.local/ps-76a561d8b7/hlc"
)

// shardWrite records one key a transaction wrote and the shard hosting it.
type shardWrite struct {
	shard *Shard
	key   string
}

// Cluster groups the shards that make up a keyspace and routes keys to them.
// A Cluster is safe for concurrent use by many transactions.
type Cluster struct {
	shards    []*Shard
	shardByID map[NodeID]*Shard
	maxOffset time.Duration
	txnSeq    uint64
}

// NewCluster assembles a cluster from the given shards. Shard ids must be
// unique.
func NewCluster(shards []*Shard) *Cluster {
	byID := make(map[NodeID]*Shard, len(shards))
	var maxOffset time.Duration
	for _, shard := range shards {
		byID[shard.id] = shard
		if d := time.Duration(shard.maxOffset); d > maxOffset {
			maxOffset = d
		}
	}
	return &Cluster{shards: append([]*Shard(nil), shards...), shardByID: byID, maxOffset: maxOffset}
}

// MaxOffset returns the cluster-wide maximum clock offset.
func (c *Cluster) MaxOffset() time.Duration { return c.maxOffset }

// Shard returns the shard with the given node id.
func (c *Cluster) Shard(id NodeID) *Shard { return c.shardByID[id] }

// Shards returns all shards in construction order.
func (c *Cluster) Shards() []*Shard { return append([]*Shard(nil), c.shards...) }

// route maps a key deterministically to one shard via FNV-1a hashing.
func (c *Cluster) route(key string) *Shard {
	h := fnv.New32a()
	_, _ = h.Write([]byte(key))
	return c.shards[int(h.Sum32()%uint32(len(c.shards)))]
}

// nextTxnID mints a cluster-unique transaction identifier. Uniqueness across
// runners matters: it is used both for timestamp-cache ownership and for
// distinguishing foreign write intents from own intents.
func (c *Cluster) nextTxnID(priority int) TxnID {
	seq := atomic.AddUint64(&c.txnSeq, 1)
	return TxnID("txn-p" + strconv.Itoa(priority) + "-" + strconv.FormatUint(seq, 10))
}

// Get delegates a transactional read to the key's shard.
func (c *Cluster) Get(txn *Txn, key string) ([]byte, error) {
	return c.route(key).Get(txn, key)
}

// Put delegates a transactional write intent to the key's shard.
func (c *Cluster) Put(txn *Txn, key string, value []byte) error {
	return c.route(key).Put(txn, key, value)
}

// commit atomically turns all of the transaction's intents into committed
// versions at commitTS. Shards are locked in a global order (node id, then
// key) so concurrent commits cannot deadlock. A timestamp-cache miss on any
// shard aborts the whole attempt and leaves every intent untouched.
func (c *Cluster) commit(txn *Txn, commitTS hlc.Timestamp) error {
	writes := txn.snapshotWrites()
	sort.Slice(writes, func(i, j int) bool {
		if writes[i].shard.id != writes[j].shard.id {
			return writes[i].shard.id < writes[j].shard.id
		}
		return writes[i].key < writes[j].key
	})

	locked := 0
	for _, w := range writes {
		w.shard.mu.Lock()
		locked++
		if !w.shard.hasIntent(txn, w.key) {
			for k := 0; k < locked; k++ {
				writes[k].shard.mu.Unlock()
			}
			return &TransactionAbortedError{TxnID: txn.id}
		}
		if err := w.shard.checkTimestampCache(txn, w.key, commitTS); err != nil {
			for k := 0; k < locked; k++ {
				writes[k].shard.mu.Unlock()
			}
			return err
		}
		if err := w.shard.checkWriteConflict(txn, w.key); err != nil {
			for k := 0; k < locked; k++ {
				writes[k].shard.mu.Unlock()
			}
			return err
		}
	}

	for _, w := range writes {
		if err := w.shard.commitIntent(txn, w.key, commitTS); err != nil {
			for k := 0; k < locked; k++ {
				writes[k].shard.mu.Unlock()
			}
			return err
		}
		w.shard.mu.Unlock()
	}
	return nil
}

// rollback removes every intent owned by the transaction from all shards it
// touched. Locking is per shard; an intent missing on a shard simply means it
// was already resolved there.
func (c *Cluster) rollback(txn *Txn) {
	for _, w := range txn.snapshotWrites() {
		w.shard.mu.Lock()
		w.shard.rollbackIntents(txn)
		w.shard.mu.Unlock()
	}
}

// snapshotReadAt is a test/inspection helper returning the newest version of
// key visible at ts without transaction bookkeeping.
func (c *Cluster) snapshotReadAt(key string, ts hlc.Timestamp) ([]byte, bool) {
	shard := c.route(key)
	shard.mu.Lock()
	defer shard.mu.Unlock()
	for _, v := range shard.versions[key] {
		if v.TS.LessEq(ts) {
			return v.Value, true
		}
	}
	return nil, false
}

// versionCount is a test/inspection helper returning the number of committed
// versions stored for key.
func (c *Cluster) versionCount(key string) int {
	shard := c.route(key)
	shard.mu.Lock()
	defer shard.mu.Unlock()
	return len(shard.versions[key])
}
