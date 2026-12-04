package selectorindex

import (
	"errors"
	"fmt"
	"sync"
)

// EventType is the incremental Watch event classification.
type EventType string

const (
	// EventAdded means an object entered a subscription's matching set.
	EventAdded EventType = "ADDED"
	// EventModified means an already-matching object changed and remains matched.
	EventModified EventType = "MODIFIED"
	// EventDeleted means an object left a subscription's matching set or was deleted.
	EventDeleted EventType = "DELETED"
)

// EventHandler receives routed events. Handlers are invoked without the engine
// lock; they must not call long-running operations synchronously.
type EventHandler func(Event)

// Event is one subscription-specific incremental routing result.
type Event struct {
	Type           EventType
	SubscriptionID string
	ObjectID       string
	Object         *Object
	OldObject      *Object
	// ChangedLabelKeys and ChangedFieldPaths contain selector-visible keys
	// whose values or presence changed for an update.
	ChangedLabelKeys  []string
	ChangedFieldPaths []string
}

func (e Event) String() string {
	return fmt.Sprintf("%s subscription=%s object=%s", e.Type, e.SubscriptionID, e.ObjectID)
}

type eventDelivery struct {
	event   Event
	handler EventHandler
}

// Watch is a channel-backed subscription handle returned by Engine.Watch.
type Watch struct {
	engine    *Engine
	id        string
	events    chan Event
	done      chan struct{}
	closeOnce sync.Once
}

// Events returns the buffered event channel.
func (w *Watch) Events() <-chan Event {
	return w.events
}

// Close unregisters the watch and releases its routing resources. The event
// channel is not closed; consumers can range until they stop or use Done.
func (w *Watch) Close() error {
	w.closeOnce.Do(func() {
		close(w.done)
	})
	if err := w.engine.Unsubscribe(w.id); err != nil && !errors.Is(err, ErrSubscriptionNotFound) {
		return err
	}
	return nil
}

// Done is closed when the watch is closed.
func (w *Watch) Done() <-chan struct{} {
	return w.done
}
