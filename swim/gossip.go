package swim

import "container/list"

// BroadcastQueue is the bounded piggyback gossip queue.
//
// Each member ID has at most one coalesced newest rumor. A rumor is attached to
// at most BroadcastTransmissionLimit(len(members), lambda, logBase) outgoing
// messages; after that budget it is evicted. Every carrier message takes at
// most batch updates, keeping per-message overhead constant. The optional
// recipient-aware selector implements the Lifeguard buddy priority: a Suspect
// rumor about the message destination is attached first so the accused node
// can refute immediately.
type BroadcastQueue struct {
	lambda   float64
	logBase  float64
	batch    int
	clusterN int
	order    *list.List
	entries  map[string]*queueEntry
}

type queueEntry struct {
	update  Update
	sent    int
	element *list.Element
}

// NewBroadcastQueue creates a queue. batch is the maximum piggyback batch per
// message; non-positive values use 8.
func NewBroadcastQueue(lambda, logBase float64, batch int) *BroadcastQueue {
	if batch <= 0 {
		batch = 8
	}
	return &BroadcastQueue{
		lambda:  lambda,
		logBase: logBase,
		batch:   batch,
		order:   list.New(),
		entries: make(map[string]*queueEntry),
	}
}

// SetClusterSize updates N used by the lambda*log(N) transmission budget.
func (q *BroadcastQueue) SetClusterSize(n int) {
	q.clusterN = n
}

// TransmissionLimit returns the current per-update send budget.
func (q *BroadcastQueue) TransmissionLimit() int {
	return BroadcastTransmissionLimit(q.clusterN, q.lambda, q.logBase)
}

// Len returns the number of coalesced pending rumors.
func (q *BroadcastQueue) Len() int {
	return len(q.entries)
}

// Add enqueues u or coalesces it with a newer/equivalent rumor for the same
// member. Older rumors are ignored. A replacement resets the transmission
// budget and moves the newest rumor to the tail for fair dissemination.
func (q *BroadcastQueue) Add(u Update) bool {
	if q.entries == nil {
		q.entries = make(map[string]*queueEntry)
	}
	if existing, ok := q.entries[u.ID]; ok {
		switch CompareUpdates(u, existing.update) {
		case -1:
			return false
		case 0:
			if existing.update.Reporter == "" && u.Reporter != "" {
				existing.update.Reporter = u.Reporter
			}
			return true
		default:
			existing.update = u
			existing.sent = 0
			q.order.MoveToBack(existing.element)
			return true
		}
	}
	element := q.order.PushBack(u.ID)
	q.entries[u.ID] = &queueEntry{update: u, element: element}
	return true
}

// TakeBatch returns and accounts for up to limit rumors to piggyback on a
// message addressed to recipient. If recipient is itself Suspect in the queue,
// its own accusation is selected first (Buddy System). A caller may supply a
// current membership buddy update that is not retained in the bounded queue;
// this guarantees the Buddy guarantee even after an old queue entry exhausted
// its transmission budget.
func (q *BroadcastQueue) TakeBatch(recipient string, limit int, buddies ...Update) []Update {
	if limit <= 0 {
		limit = q.batch
	}

	selected := make([]Update, 0, min(limit, len(q.entries)+1))
	used := make(map[string]bool)

	if recipient != "" {
		if entry, ok := q.entries[recipient]; ok && entry.update.State == StateSuspect {
			selected = append(selected, entry.update)
			used[recipient] = true
			q.accountSent(recipient)
		} else if len(buddies) > 0 && buddies[0].ID == recipient && buddies[0].State == StateSuspect {
			selected = append(selected, buddies[0])
			used[recipient] = true
		}
	}

	for element := q.order.Front(); element != nil && len(selected) < limit; {
		id := element.Value.(string)
		next := element.Next()
		if used[id] {
			element = next
			continue
		}
		entry := q.entries[id]
		if entry == nil {
			q.order.Remove(element)
			element = next
			continue
		}
		selected = append(selected, entry.update)
		used[id] = true
		q.accountSent(id)
		if _, stillPending := q.entries[id]; stillPending {
			q.order.MoveToBack(element)
		}
		element = next
	}

	return selected
}

// Pending returns a copy of pending updates in queue order.
func (q *BroadcastQueue) Pending() []Update {
	out := make([]Update, 0, len(q.entries))
	for element := q.order.Front(); element != nil; element = element.Next() {
		id := element.Value.(string)
		if entry := q.entries[id]; entry != nil {
			out = append(out, entry.update)
		}
	}
	return out
}

func (q *BroadcastQueue) accountSent(id string) {
	entry := q.entries[id]
	if entry == nil {
		return
	}
	entry.sent++
	if entry.sent >= q.TransmissionLimit() {
		delete(q.entries, id)
		q.order.Remove(entry.element)
	}
}
