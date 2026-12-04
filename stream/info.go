package stream

import "sort"

// PendingSummary is the aggregate form of XPENDING.
type PendingSummary struct {
	Total       int64
	MinID       ID
	MaxID       ID
	HasRange    bool
	PerConsumer []ConsumerPendingCount
}

// ConsumerPendingCount reports how many pending entries one consumer owns.
type ConsumerPendingCount struct {
	Consumer string
	Count    int64
}

// PendingDetail describes one entry of the PEL in the detailed XPENDING form.
type PendingDetail struct {
	ID            ID
	Consumer      string
	IdleMs        int64
	DeliveryCount int64
}

// XPendingSummary returns the aggregate PEL view for a group.
func (s *Stream) XPendingSummary(group string) (PendingSummary, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()

	g, ok := s.groups[group]
	if !ok {
		return PendingSummary{}, ErrGroupNotFound
	}

	sum := PendingSummary{Total: int64(len(g.pel))}
	ids := make([]ID, 0, len(g.pel))
	for id := range g.pel {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i].Less(ids[j]) })
	if len(ids) > 0 {
		sum.MinID = ids[0]
		sum.MaxID = ids[len(ids)-1]
		sum.HasRange = true
	}

	names := make([]string, 0, len(g.consumers))
	for name := range g.consumers {
		names = append(names, name)
	}
	sort.Strings(names)
	for _, name := range names {
		sum.PerConsumer = append(sum.PerConsumer, ConsumerPendingCount{
			Consumer: name,
			Count:    int64(len(g.consumers[name].pending)),
		})
	}
	return sum, nil
}

// XPendingDetail returns the detailed PEL entries for a group with IDs in
// [min, max], capped at count entries.
func (s *Stream) XPendingDetail(group string, min, max ID, count int64) ([]PendingDetail, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()

	g, ok := s.groups[group]
	if !ok {
		return nil, ErrGroupNotFound
	}

	ids := make([]ID, 0, len(g.pel))
	for id := range g.pel {
		if id.Compare(min) >= 0 && id.Compare(max) <= 0 {
			ids = append(ids, id)
		}
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i].Less(ids[j]) })

	now := s.nowMsLocked()
	var out []PendingDetail
	for _, id := range ids {
		if count > 0 && int64(len(out)) >= count {
			break
		}
		out = append(out, PendingDetail{
			ID:            id,
			Consumer:      g.pel[id].consumer,
			IdleMs:        now - g.pel[id].deliveryTime,
			DeliveryCount: g.pel[id].deliveryCount,
		})
	}
	return out, nil
}

// GroupInfo is the XINFO GROUPS view for one consumer group.
type GroupInfo struct {
	Name             string
	Consumers        int
	Pending          int64
	LastDeliveredID  ID
	HasLastDelivered bool
	EntriesRead      int64
	Lag              int64
	LagValid         bool
}

// Lag computes the group lag with the same rules as Redis XINFO GROUPS.
//
// The lag is null (LagValid == false) when the group's last-delivered-id is
// strictly smaller than the stream's max-deleted-entry-id: entries the group
// never read have been trimmed, so an exact answer is impossible. When the
// two are equal every trimmed entry had been delivered, and
// entriesAdded - entriesRead stays exact.
func (s *Stream) Lag(group string) (int64, bool, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()

	g, ok := s.groups[group]
	if !ok {
		return 0, false, ErrGroupNotFound
	}
	lag, valid := s.lagLocked(g)
	return lag, valid, nil
}

// lagLocked computes the lag; the caller holds s.mu.
func (s *Stream) lagLocked(g *Group) (int64, bool) {
	if s.hasMaxDeleted && g.hasLastDelivered && g.lastDeliveredID.Compare(s.maxDeletedID) < 0 {
		return 0, false
	}
	lag := s.entriesAdded - g.entriesRead
	if lag < 0 {
		lag = 0
	}
	return lag, true
}

// XInfoGroups returns the XINFO GROUPS snapshot of every group.
func (s *Stream) XInfoGroups() ([]GroupInfo, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()

	names := make([]string, 0, len(s.groups))
	for name := range s.groups {
		names = append(names, name)
	}
	sort.Strings(names)

	out := make([]GroupInfo, 0, len(names))
	for _, name := range names {
		g := s.groups[name]
		info := GroupInfo{
			Name:             name,
			Consumers:        len(g.consumers),
			Pending:          int64(len(g.pel)),
			LastDeliveredID:  g.lastDeliveredID,
			HasLastDelivered: g.hasLastDelivered,
			EntriesRead:      g.entriesRead,
		}
		info.Lag, info.LagValid = s.lagLocked(g)
		out = append(out, info)
	}
	return out, nil
}

// ConsumerInfo is the XINFO CONSUMERS view for one consumer.
type ConsumerInfo struct {
	Name    string
	Pending int64
	IdleMs  int64
	SeenMs  int64
}

// XInfoConsumers returns the XINFO CONSUMERS snapshot of a group.
func (s *Stream) XInfoConsumers(group string) ([]ConsumerInfo, error) {
	s.mu.RLock()
	defer s.mu.RUnlock()

	g, ok := s.groups[group]
	if !ok {
		return nil, ErrGroupNotFound
	}

	names := make([]string, 0, len(g.consumers))
	for name := range g.consumers {
		names = append(names, name)
	}
	sort.Strings(names)

	now := s.nowMsLocked()
	out := make([]ConsumerInfo, 0, len(names))
	for _, name := range names {
		c := g.consumers[name]
		out = append(out, ConsumerInfo{
			Name:    name,
			Pending: int64(len(c.pending)),
			IdleMs:  now - c.seen,
			SeenMs:  c.seen,
		})
	}
	return out, nil
}

// GroupNames returns the names of all groups on the stream, sorted.
func (s *Stream) GroupNames() []string {
	s.mu.RLock()
	defer s.mu.RUnlock()
	names := make([]string, 0, len(s.groups))
	for name := range s.groups {
		names = append(names, name)
	}
	sort.Strings(names)
	return names
}
