package zipstream

import "sync"

// Record is one fully parsed entry: the verified metadata and the complete
// uncompressed payload.
type Record struct {
	Entry   Entry
	Payload []byte
}

// Collector is a [Handler] that accumulates every entry and its payload.
// It is safe for use with the internal Deflate payload goroutine.
type Collector struct {
	mu      sync.Mutex
	records []Record
	curIdx  int
}

// NewCollector returns an empty Collector.
func NewCollector() *Collector { return &Collector{curIdx: -1} }

// OnEntryStart implements Handler.
func (c *Collector) OnEntryStart(e *Entry) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.records = append(c.records, Record{Entry: *e})
	c.curIdx = len(c.records) - 1
	return nil
}

// OnPayload implements Handler.
func (c *Collector) OnPayload(chunk []byte) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.curIdx >= 0 && c.curIdx < len(c.records) {
		c.records[c.curIdx].Payload = append(c.records[c.curIdx].Payload, chunk...)
	}
	return nil
}

// OnEntryEnd implements Handler.
func (c *Collector) OnEntryEnd(e *Entry) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.curIdx >= 0 && c.curIdx < len(c.records) {
		c.records[c.curIdx].Entry = *e
	}
	return nil
}

// Records returns the collected records in entry sequence order. The
// returned slice and payloads are owned by the Collector; copy before
// retaining across a Reset.
func (c *Collector) Records() []Record {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.records
}

// Reset clears all collected records.
func (c *Collector) Reset() {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.records = nil
	c.curIdx = -1
}
