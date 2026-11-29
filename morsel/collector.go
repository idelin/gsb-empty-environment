package morsel

import "sync"

// Collector is the thread-safe query output sink. When Limit > 0 it
// truncates output at the limit and stops the whole query via
// QueryContext.StopLimit.
type Collector struct {
	mu     sync.Mutex
	Chunks []*DataChunk
	Rows   int64
	Limit  int64
	qc     *QueryContext
}

// NewCollector creates a Collector bound to qc; limit <= 0 means
// unlimited.
func NewCollector(qc *QueryContext, limit int64) *Collector {
	return &Collector{Limit: limit, qc: qc}
}

// Emit appends a chunk to the output, enforcing the LIMIT.
func (c *Collector) Emit(ch *DataChunk) {
	if ch == nil || ch.N == 0 {
		return
	}
	c.mu.Lock()
	if c.Limit > 0 && c.Rows+int64(ch.N) > c.Limit {
		ch = ch.Truncate(int(c.Limit - c.Rows))
	}
	c.Chunks = append(c.Chunks, ch)
	c.Rows += int64(ch.N)
	hit := c.Limit > 0 && c.Rows >= c.Limit
	c.mu.Unlock()
	if hit {
		c.qc.StopLimit()
	}
}
