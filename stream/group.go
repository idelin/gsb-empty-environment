package stream

import "sort"

// pendingEntry mirrors the Redis NPE (stream NACK structure): one record per
// unacknowledged message, shared by the group-global PEL and the owning
// consumer's PEL.
type pendingEntry struct {
	id            ID
	consumer      string
	deliveryTime  int64 // unix milliseconds of the last delivery / claim
	deliveryCount int64
}

// Consumer is a single reader registered inside a consumer group.
type Consumer struct {
	name    string
	seen    int64 // unix milliseconds of the last interaction
	pending map[ID]*pendingEntry
}

// Group is a consumer group. All fields are guarded by the owning Stream's
// mutex; never touch them without holding it.
type Group struct {
	name             string
	lastDeliveredID  ID
	hasLastDelivered bool
	// entriesRead counts entries ever delivered to the group, including
	// NOACK deliveries. Together with Stream.entriesAdded it drives lag.
	entriesRead int64
	// pel is the group-global PEL keyed by entry ID.
	pel map[ID]*pendingEntry
	// consumers is keyed by consumer name.
	consumers map[string]*Consumer
}

// ReadGroupOptions carries the XREADGROUP modifiers.
type ReadGroupOptions struct {
	// Count limits the number of returned entries; <= 0 means unlimited.
	Count int64
	// NoAck mirrors NOACK: delivered entries are not inserted in any PEL.
	NoAck bool
}

// touchConsumerLocked returns the named consumer, creating it on first use,
// and records the interaction time. The caller holds s.mu.
func (s *Stream) touchConsumerLocked(g *Group, consumer string, nowMs int64) *Consumer {
	c, ok := g.consumers[consumer]
	if !ok {
		c = &Consumer{
			name:    consumer,
			pending: make(map[ID]*pendingEntry),
		}
		g.consumers[consumer] = c
	}
	c.seen = nowMs
	return c
}

func parseStartID(s string) (ID, bool, error) {
	if s == "$" {
		return ID{}, true, nil
	}
	id, err := ParseID(s)
	if err != nil {
		return ID{}, false, err
	}
	return id, false, nil
}

// XGroupCreate creates a consumer group. startID accepts an explicit ID, "0-0"
// (deliver the whole stream from the beginning) or "$" (only entries added
// after group creation). mkStream mirrors MKSTREAM: when true and the stream
// is empty it is created implicitly.
func (s *Stream) XGroupCreate(group, startID string, mkStream bool) error {
	id, isDollar, err := parseStartID(startID)
	if err != nil {
		return err
	}

	s.mu.Lock()
	defer s.mu.Unlock()

	if _, ok := s.groups[group]; ok {
		return ErrGroupExists
	}
	if len(s.order) == 0 && !mkStream {
		return ErrStreamNotFound
	}

	g := &Group{
		name:      group,
		pel:       make(map[ID]*pendingEntry),
		consumers: make(map[string]*Consumer),
	}
	if isDollar {
		// "$": skip everything currently in the stream.
		g.lastDeliveredID = s.lastID
		g.hasLastDelivered = s.hasLast
		g.entriesRead = s.entriesAdded
	} else {
		// Explicit start id: Redis stores start-1 as last-delivered-id so
		// the first ">" read begins exactly at start. For 0-0 (the minimum
		// possible ID) there is no predecessor and the marker stays empty.
		g.lastDeliveredID = predecessorID(id)
		g.hasLastDelivered = id.Compare(ZeroID) > 0
		// Count existing entries strictly before the start boundary.
		idx := sort.Search(len(s.order), func(i int) bool {
			return s.order[i].Compare(id) >= 0
		})
		g.entriesRead = int64(idx)
	}
	s.groups[group] = g
	return nil
}

// XDestroyGroup removes a consumer group.
func (s *Stream) XDestroyGroup(group string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if _, ok := s.groups[group]; !ok {
		return ErrGroupNotFound
	}
	delete(s.groups, group)
	return nil
}

// XGroupDelConsumer deletes a consumer and returns the number of its pending
// entries. The entries stay in the group-global PEL so they remain
// claimable by other consumers.
func (s *Stream) XGroupDelConsumer(group, consumer string) (int64, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	g, ok := s.groups[group]
	if !ok {
		return 0, ErrGroupNotFound
	}
	c, ok := g.consumers[consumer]
	if !ok {
		return 0, ErrConsumerNotFound
	}
	n := int64(len(c.pending))
	delete(g.consumers, consumer)
	return n, nil
}

// XReadGroup implements XREADGROUP. idArg is either ">" (new entries never
// delivered to the group) or an explicit ID such as "0-0" (replay the named
// consumer's own pending entries at or after that ID).
func (s *Stream) XReadGroup(group, consumer, idArg string, opts ReadGroupOptions) ([]Entry, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	g, ok := s.groups[group]
	if !ok {
		return nil, ErrGroupNotFound
	}
	nowMs := s.clock().UnixMilli()
	c := s.touchConsumerLocked(g, consumer, nowMs)

	if idArg == ">" {
		return s.readGroupNewLocked(g, c, nowMs, opts), nil
	}

	start, err := ParseID(idArg)
	if err != nil {
		return nil, err
	}
	return s.readGroupHistoryLocked(g, c, start, opts), nil
}

// readGroupNewLocked serves the ">" path: it advances last-delivered-id,
// dispatches entries never delivered before, and registers them in both PELs
// unless NOACK is set. The caller holds s.mu.
func (s *Stream) readGroupNewLocked(g *Group, c *Consumer, nowMs int64, opts ReadGroupOptions) []Entry {
	start := sort.Search(len(s.order), func(i int) bool {
		if !g.hasLastDelivered {
			return true
		}
		return s.order[i].Compare(g.lastDeliveredID) > 0
	})

	var out []Entry
	for i := start; i < len(s.order); i++ {
		if opts.Count > 0 && int64(len(out)) >= opts.Count {
			break
		}
		id := s.order[i]
		g.lastDeliveredID = id
		g.hasLastDelivered = true
		g.entriesRead++

		if !opts.NoAck {
			pe := &pendingEntry{
				id:            id,
				consumer:      c.name,
				deliveryTime:  nowMs,
				deliveryCount: 1,
			}
			g.pel[id] = pe
			c.pending[id] = pe
		}
		out = append(out, Entry{ID: id, Values: cloneStrings(s.values[id])})
	}
	return out
}

// readGroupHistoryLocked serves the explicit-ID path: only the consumer's own
// still-present pending entries at or after start are replayed. The idle
// timer and delivery counters are deliberately untouched. The caller holds
// s.mu.
func (s *Stream) readGroupHistoryLocked(g *Group, c *Consumer, start ID, opts ReadGroupOptions) []Entry {
	ids := make([]ID, 0, len(c.pending))
	for id := range c.pending {
		if id.Compare(start) >= 0 {
			ids = append(ids, id)
		}
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i].Less(ids[j]) })

	var out []Entry
	for _, id := range ids {
		if opts.Count > 0 && int64(len(out)) >= opts.Count {
			break
		}
		// Ghost PEL entries whose stream entry was XDEL/XTRIM-ed are skipped
		// here and reclaimed by XAUTOCLAIM, matching Redis behaviour.
		if !s.entryExistsLocked(id) {
			continue
		}
		out = append(out, Entry{ID: id, Values: cloneStrings(s.values[id])})
	}
	return out
}

// XAck removes entries from both the group-global PEL and the owning
// consumer's PEL. It returns the number of entries actually acknowledged;
// unknown or already-acked IDs are counted as zero rather than errors.
func (s *Stream) XAck(group string, ids ...ID) (int64, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	g, ok := s.groups[group]
	if !ok {
		return 0, ErrGroupNotFound
	}

	var n int64
	for _, id := range ids {
		pe, ok := g.pel[id]
		if !ok {
			continue
		}
		if c, ok := g.consumers[pe.consumer]; ok {
			delete(c.pending, id)
		}
		delete(g.pel, id)
		n++
	}
	return n, nil
}

// nowMsLocked returns the stream clock in unix milliseconds.
func (s *Stream) nowMsLocked() int64 {
	return s.clock().UnixMilli()
}
