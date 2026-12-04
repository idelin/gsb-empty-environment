package selectorindex

import (
	"errors"
	"sort"
	"sync"
)

var (
	// ErrObjectNotFound is returned when deleting or reading an unknown object.
	ErrObjectNotFound = errors.New("selectorindex: object not found")
	// ErrSubscriptionExists is returned when a subscription ID is reused.
	ErrSubscriptionExists = errors.New("selectorindex: subscription already exists")
	// ErrSubscriptionNotFound is returned when unsubscribing an unknown ID.
	ErrSubscriptionNotFound = errors.New("selectorindex: subscription not found")
)

// SubscribeOption configures subscription registration.
type SubscribeOption func(*subscribeOptions)

type subscribeOptions struct {
	replayCurrent bool
}

// WithReplayCurrent enqueues ADDED events for every object currently matching
// the new subscription. Without it, the engine initializes matching state
// silently and only routes subsequent mutations.
func WithReplayCurrent() SubscribeOption {
	return func(options *subscribeOptions) { options.replayCurrent = true }
}

// Engine is a concurrency-safe bidirectional inverted-index matching engine.
//
// Forward direction:
//
//	key=value / key presence indexes map object constraints to object IDs.
//
// Reverse direction:
//
//	constraint keys and primary routing keys map object mutations to
//	subscription IDs. A maintained subscription/object match relation supplies
//	the MODIFIED path for updates that do not touch selector keys.
type Engine struct {
	mu sync.RWMutex

	objects map[string]*objectSnapshot

	// Forward object indexes.
	labelValueIndex map[string]map[string]stringSet
	labelKeyIndex   map[string]stringSet
	fieldValueIndex map[string]map[string]stringSet
	fieldPathIndex  map[string]stringSet

	// Subscription registry and reverse indexes.
	subscriptions      map[string]*subscriptionState
	labelReverseIndex  map[string]stringSet
	fieldReverseIndex  map[string]stringSet
	primaryLabelIndex  map[string]stringSet
	primaryFieldIndex  map[string]stringSet
	broadSubscriptions stringSet

	// Materialized match relation used for exact incremental classification.
	subscriptionObjects map[string]stringSet
	objectSubscriptions map[string]stringSet

	// routeScratch is reused while the write lock serializes mutations.
	routeScratch stringSet
}

type subscriptionState struct {
	id               string
	selector         *Selector
	handler          EventHandler
	primaryLabelKey  string
	primaryFieldPath string
}

// EngineStats is a small snapshot of index cardinality for diagnostics.
type EngineStats struct {
	Objects              int
	Subscriptions        int
	LabelKeys            int
	FieldPaths           int
	LabelReverseKeys     int
	FieldReversePaths    int
	PrimaryLabelKeys     int
	PrimaryFieldPaths    int
	BroadSubscriptions   int
	ActiveMatchRelations int
}

// NewEngine creates an empty engine.
func NewEngine() *Engine {
	return &Engine{
		objects:             make(map[string]*objectSnapshot),
		labelValueIndex:     make(map[string]map[string]stringSet),
		labelKeyIndex:       make(map[string]stringSet),
		fieldValueIndex:     make(map[string]map[string]stringSet),
		fieldPathIndex:      make(map[string]stringSet),
		subscriptions:       make(map[string]*subscriptionState),
		labelReverseIndex:   make(map[string]stringSet),
		fieldReverseIndex:   make(map[string]stringSet),
		primaryLabelIndex:   make(map[string]stringSet),
		primaryFieldIndex:   make(map[string]stringSet),
		broadSubscriptions:  newStringSet(),
		subscriptionObjects: make(map[string]stringSet),
		objectSubscriptions: make(map[string]stringSet),
		routeScratch:        newStringSet(),
	}
}

// Stats returns index sizes under a read lock.
func (e *Engine) Stats() EngineStats {
	e.mu.RLock()
	defer e.mu.RUnlock()

	activeRelations := 0
	for _, objects := range e.subscriptionObjects {
		activeRelations += len(objects)
	}
	return EngineStats{
		Objects:              len(e.objects),
		Subscriptions:        len(e.subscriptions),
		LabelKeys:            len(e.labelKeyIndex),
		FieldPaths:           len(e.fieldPathIndex),
		LabelReverseKeys:     len(e.labelReverseIndex),
		FieldReversePaths:    len(e.fieldReverseIndex),
		PrimaryLabelKeys:     len(e.primaryLabelIndex),
		PrimaryFieldPaths:    len(e.primaryFieldIndex),
		BroadSubscriptions:   len(e.broadSubscriptions),
		ActiveMatchRelations: activeRelations,
	}
}

// ObjectCount returns the number of indexed objects.
func (e *Engine) ObjectCount() int {
	e.mu.RLock()
	defer e.mu.RUnlock()
	return len(e.objects)
}

// SubscriptionCount returns the number of registered subscriptions.
func (e *Engine) SubscriptionCount() int {
	e.mu.RLock()
	defer e.mu.RUnlock()
	return len(e.subscriptions)
}

// RoutingSubscriptionIDs returns subscription IDs registered against a label
// constraint key in the reverse routing index. The result is sorted.
func (e *Engine) RoutingSubscriptionIDs(labelKey string) []string {
	e.mu.RLock()
	defer e.mu.RUnlock()
	return setToSortedSlice(e.labelReverseIndex[labelKey])
}

// GetObject returns a defensive clone of an indexed object.
func (e *Engine) GetObject(objectID string) (*Object, bool) {
	e.mu.RLock()
	defer e.mu.RUnlock()
	snapshot, ok := e.objects[objectID]
	if !ok {
		return nil, false
	}
	return snapshot.cloneObject(), true
}

// QueryIDs returns sorted IDs of all objects matching selector. Positive
// equality/in/exists constraints are resolved through inverted sets before
// residual negative and field conditions are evaluated.
func (e *Engine) QueryIDs(selector *Selector) []string {
	e.mu.RLock()
	defer e.mu.RUnlock()
	return e.queryIDsLocked(selector)
}

// Query returns defensive clones of all matching objects in ID order.
func (e *Engine) Query(selector *Selector) []*Object {
	e.mu.RLock()
	defer e.mu.RUnlock()
	ids := e.queryIDsLocked(selector)
	result := make([]*Object, 0, len(ids))
	for _, id := range ids {
		result = append(result, e.objects[id].cloneObject())
	}
	return result
}

func (e *Engine) queryIDsLocked(selector *Selector) []string {
	if selector == nil {
		selector = NewSelector(nil, nil)
	}
	if selector.IsContradictory() {
		return []string{}
	}

	type positiveConstraint struct {
		estimate int
		label    *LabelRequirement
		field    *FieldRequirement
	}
	constraints := make([]positiveConstraint, 0, len(selector.Label.Requirements)+len(selector.Field.Requirements))
	for i := range selector.Label.Requirements {
		requirement := selector.Label.Requirements[i]
		key := requirement.Key.String()
		switch requirement.Operator {
		case LabelOpEqual, LabelOpDoubleEqual:
			constraints = append(constraints, positiveConstraint{
				estimate: len(e.labelValueIndex[key][requirement.Values[0]]),
				label:    &selector.Label.Requirements[i],
			})
		case LabelOpIn:
			estimate := 0
			for _, value := range requirement.Values {
				estimate += len(e.labelValueIndex[key][value])
			}
			constraints = append(constraints, positiveConstraint{estimate: estimate, label: &selector.Label.Requirements[i]})
		case LabelOpExists:
			constraints = append(constraints, positiveConstraint{
				estimate: len(e.labelKeyIndex[key]),
				label:    &selector.Label.Requirements[i],
			})
		}
	}
	for i := range selector.Field.Requirements {
		requirement := selector.Field.Requirements[i]
		if requirement.Operator == FieldOpEqual || requirement.Operator == FieldOpDoubleEqual {
			constraints = append(constraints, positiveConstraint{
				estimate: len(e.fieldValueIndex[requirement.Path][requirement.Value]),
				field:    &selector.Field.Requirements[i],
			})
		}
	}
	sort.SliceStable(constraints, func(i, j int) bool {
		return constraints[i].estimate < constraints[j].estimate
	})

	var candidate stringSet
	haveCandidate := false
	applySetConstraint := func(set stringSet) {
		if !haveCandidate {
			candidate = set.clone()
			haveCandidate = true
			return
		}
		candidate = intersectStringSets(candidate, set)
	}
	for _, constraint := range constraints {
		if constraint.label != nil {
			requirement := constraint.label
			key := requirement.Key.String()
			switch requirement.Operator {
			case LabelOpEqual, LabelOpDoubleEqual:
				applySetConstraint(e.labelValueIndex[key][requirement.Values[0]])
			case LabelOpExists:
				applySetConstraint(e.labelKeyIndex[key])
			case LabelOpIn:
				if !haveCandidate {
					union := newStringSet()
					for _, value := range requirement.Values {
						addStringSet(union, e.labelValueIndex[key][value])
					}
					candidate = union
					haveCandidate = true
				} else {
					for objectID := range candidate {
						matches := false
						for _, value := range requirement.Values {
							if e.labelValueIndex[key][value].has(objectID) {
								matches = true
								break
							}
						}
						if !matches {
							delete(candidate, objectID)
						}
					}
				}
			}
			if len(candidate) == 0 {
				break
			}
			continue
		}
		requirement := constraint.field
		applySetConstraint(e.fieldValueIndex[requirement.Path][requirement.Value])
		if len(candidate) == 0 {
			break
		}
	}

	if !haveCandidate {
		candidate = newStringSet()
		for id := range e.objects {
			candidate.add(id)
		}
	}

	result := make([]string, 0, len(candidate))
	for id := range candidate {
		snapshot := e.objects[id]
		if snapshot == nil {
			continue
		}
		if selector.Matches(snapshot.labels, snapshot.fields) {
			result = append(result, id)
		}
	}
	sort.Strings(result)
	return result
}

// Subscribe registers a selector and optional synchronous event handler.
// The handler is invoked after the engine lock is released.
func (e *Engine) Subscribe(id string, selector *Selector, handler EventHandler, options ...SubscribeOption) error {
	if id == "" {
		return errors.New("selectorindex: subscription id must not be empty")
	}
	config := subscribeOptions{}
	for _, option := range options {
		option(&config)
	}
	if selector == nil {
		selector = NewSelector(nil, nil)
	} else {
		selector = selector.Clone()
	}

	e.mu.Lock()
	if _, exists := e.subscriptions[id]; exists {
		e.mu.Unlock()
		return ErrSubscriptionExists
	}

	state := &subscriptionState{
		id:               id,
		selector:         selector,
		handler:          handler,
		primaryLabelKey:  choosePrimaryLabelKey(selector),
		primaryFieldPath: choosePrimaryFieldPath(selector),
	}
	e.subscriptions[id] = state
	e.addSubscriptionIndexesLocked(state)

	matches := e.queryIDsLocked(selector)
	e.subscriptionObjects[id] = newStringSet(matches...)
	for _, objectID := range matches {
		e.ensureObjectSubscriptions(objectID).add(id)
	}

	replay := make([]Event, 0, len(matches))
	if config.replayCurrent {
		for _, objectID := range matches {
			replay = append(replay, Event{
				Type:           EventAdded,
				SubscriptionID: id,
				ObjectID:       objectID,
				Object:         e.objects[objectID].cloneObject(),
			})
		}
	}
	e.mu.Unlock()

	if handler != nil {
		for _, event := range replay {
			handler(event)
		}
	}
	return nil
}

// Unsubscribe removes a subscription, its reverse index postings, and all
// materialized match relations.
func (e *Engine) Unsubscribe(id string) error {
	e.mu.Lock()
	defer e.mu.Unlock()

	state, ok := e.subscriptions[id]
	if !ok {
		return ErrSubscriptionNotFound
	}
	e.removeSubscriptionIndexesLocked(state)

	for objectID := range e.subscriptionObjects[id] {
		e.objectSubscriptions[objectID].remove(id)
		if len(e.objectSubscriptions[objectID]) == 0 {
			delete(e.objectSubscriptions, objectID)
		}
	}
	delete(e.subscriptionObjects, id)
	delete(e.subscriptions, id)
	return nil
}

// Watch creates a channel-backed subscription. The channel is buffered and
// events are delivered using non-blocking selection against Watch.Done; callers
// should read promptly or use Subscribe with a callback for backpressure.
func (e *Engine) Watch(id string, selector *Selector, bufferSize int) (*Watch, error) {
	if bufferSize <= 0 {
		bufferSize = 64
	}
	watch := &Watch{
		engine: e,
		id:     id,
		events: make(chan Event, bufferSize),
		done:   make(chan struct{}),
	}
	handler := func(event Event) {
		select {
		case watch.events <- event:
		case <-watch.done:
		}
	}
	if err := e.Subscribe(id, selector, handler); err != nil {
		return nil, err
	}
	return watch, nil
}

// UpsertObject inserts or replaces an object and routes incremental events to
// all affected subscriptions. It returns every generated subscription event
// in deterministic SubscriptionID order.
func (e *Engine) UpsertObject(object *Object) ([]Event, error) {
	snapshot, err := newObjectSnapshot(object)
	if err != nil {
		return nil, err
	}

	e.mu.Lock()
	old := e.objects[snapshot.id]
	var changedLabelKeys, changedFieldPaths []string
	if old != nil {
		changedLabelKeys = diffStringMaps(old.labels, snapshot.labels)
		changedFieldPaths = diffStringMaps(old.fields, snapshot.fields)
	} else {
		changedLabelKeys = mapKeysSorted(snapshot.labels)
		changedFieldPaths = mapKeysSorted(snapshot.fields)
	}

	candidates := e.routeCandidatesLocked(snapshot.id, changedLabelKeys, changedFieldPaths, old == nil)
	events := make([]Event, 0)
	deliveries := make([]eventDelivery, 0)

	for subscriptionID := range candidates {
		subscription := e.subscriptions[subscriptionID]
		if subscription == nil {
			continue
		}

		newMatches := subscription.selector.Matches(snapshot.labels, snapshot.fields)
		_, wasCurrentMatch := e.objectSubscriptions[snapshot.id][subscriptionID]

		var eventType EventType
		emit := false
		switch {
		case old == nil && newMatches:
			eventType, emit = EventAdded, true
			e.setMatchLocked(subscriptionID, snapshot.id, true)
		case old != nil && wasCurrentMatch && newMatches:
			eventType, emit = EventModified, true
			e.setMatchLocked(subscriptionID, snapshot.id, true)
		case old != nil && wasCurrentMatch && !newMatches:
			eventType, emit = EventDeleted, true
			e.setMatchLocked(subscriptionID, snapshot.id, false)
		case old != nil && !wasCurrentMatch && newMatches:
			eventType, emit = EventAdded, true
			e.setMatchLocked(subscriptionID, snapshot.id, true)
		}
		if !emit {
			continue
		}

		event := Event{
			Type:              eventType,
			SubscriptionID:    subscriptionID,
			ObjectID:          snapshot.id,
			Object:            snapshot.cloneObject(),
			ChangedLabelKeys:  changedLabelKeys,
			ChangedFieldPaths: changedFieldPaths,
		}
		if old != nil {
			event.OldObject = old.cloneObject()
			event.ChangedLabelKeys = changedLabelKeys
			event.ChangedFieldPaths = changedFieldPaths
		}
		events = append(events, event)
		deliveries = append(deliveries, eventDelivery{event: event, handler: subscription.handler})
	}

	if old != nil {
		e.unindexObjectLocked(old)
	}
	e.indexObjectLocked(snapshot)
	e.objects[snapshot.id] = snapshot

	sortEventsBySubscription(events, deliveries)
	e.mu.Unlock()

	for _, delivery := range deliveries {
		if delivery.handler != nil {
			delivery.handler(delivery.event)
		}
	}
	return events, nil
}

// DeleteObject removes an object and emits DELETED for every subscription
// whose selector matched the previous snapshot.
func (e *Engine) DeleteObject(objectID string) ([]Event, error) {
	if objectID == "" {
		return nil, ErrObjectNotFound
	}

	e.mu.Lock()
	old := e.objects[objectID]
	if old == nil {
		e.mu.Unlock()
		return nil, ErrObjectNotFound
	}

	events := make([]Event, 0)
	deliveries := make([]eventDelivery, 0)
	for subscriptionID := range e.objectSubscriptions[objectID] {
		subscription := e.subscriptions[subscriptionID]
		if subscription == nil {
			continue
		}
		matches := subscription.selector.Matches(old.labels, old.fields)
		e.setMatchLocked(subscriptionID, objectID, false)
		if !matches {
			continue
		}
		event := Event{
			Type:           EventDeleted,
			SubscriptionID: subscriptionID,
			ObjectID:       objectID,
			Object:         old.cloneObject(),
			OldObject:      old.cloneObject(),
		}
		events = append(events, event)
		deliveries = append(deliveries, eventDelivery{event: event, handler: subscription.handler})
	}

	e.unindexObjectLocked(old)
	delete(e.objects, objectID)
	delete(e.objectSubscriptions, objectID)

	sortEventsBySubscription(events, deliveries)
	e.mu.Unlock()

	for _, delivery := range deliveries {
		if delivery.handler != nil {
			delivery.handler(delivery.event)
		}
	}
	return events, nil
}

func (e *Engine) routeCandidatesLocked(objectID string, changedLabelKeys, changedFieldPaths []string, includeBroad bool) stringSet {
	candidates := e.routeScratch
	clear(candidates)
	addStringSet(candidates, e.objectSubscriptions[objectID])
	for _, key := range changedLabelKeys {
		addStringSet(candidates, e.labelReverseIndex[key])
	}
	for _, path := range changedFieldPaths {
		addStringSet(candidates, e.fieldReverseIndex[path])
	}
	if includeBroad {
		addStringSet(candidates, e.broadSubscriptions)
	}
	return candidates
}

func (e *Engine) setMatchLocked(subscriptionID, objectID string, matches bool) {
	if e.subscriptionObjects[subscriptionID] == nil {
		e.subscriptionObjects[subscriptionID] = newStringSet()
	}
	if matches {
		e.subscriptionObjects[subscriptionID].add(objectID)
		e.ensureObjectSubscriptions(objectID).add(subscriptionID)
		return
	}
	e.subscriptionObjects[subscriptionID].remove(objectID)
	if len(e.subscriptionObjects[subscriptionID]) == 0 {
		delete(e.subscriptionObjects, subscriptionID)
	}
	if e.objectSubscriptions[objectID] != nil {
		e.objectSubscriptions[objectID].remove(subscriptionID)
		if len(e.objectSubscriptions[objectID]) == 0 {
			delete(e.objectSubscriptions, objectID)
		}
	}
}

func (e *Engine) ensureObjectSubscriptions(objectID string) stringSet {
	set := e.objectSubscriptions[objectID]
	if set == nil {
		set = newStringSet()
		e.objectSubscriptions[objectID] = set
	}
	return set
}

func (e *Engine) addSubscriptionIndexesLocked(state *subscriptionState) {
	selector := state.selector
	for i := range selector.Label.Requirements {
		key := selector.Label.Requirements[i].Key.String()
		addToKeySet(e.labelReverseIndex, key, state.id)
	}
	for i := range selector.Field.Requirements {
		path := selector.Field.Requirements[i].Path
		addToKeySet(e.fieldReverseIndex, path, state.id)
	}
	if state.primaryLabelKey != "" {
		addToKeySet(e.primaryLabelIndex, state.primaryLabelKey, state.id)
	}
	if state.primaryFieldPath != "" {
		addToKeySet(e.primaryFieldIndex, state.primaryFieldPath, state.id)
	}
	if isBroadSelector(selector) {
		e.broadSubscriptions.add(state.id)
	}
}

func (e *Engine) removeSubscriptionIndexesLocked(state *subscriptionState) {
	selector := state.selector
	for i := range selector.Label.Requirements {
		key := selector.Label.Requirements[i].Key.String()
		removeFromKeySet(e.labelReverseIndex, key, state.id)
	}
	for i := range selector.Field.Requirements {
		path := selector.Field.Requirements[i].Path
		removeFromKeySet(e.fieldReverseIndex, path, state.id)
	}
	if state.primaryLabelKey != "" {
		removeFromKeySet(e.primaryLabelIndex, state.primaryLabelKey, state.id)
	}
	if state.primaryFieldPath != "" {
		removeFromKeySet(e.primaryFieldIndex, state.primaryFieldPath, state.id)
	}
	e.broadSubscriptions.remove(state.id)
}

func (e *Engine) indexObjectLocked(snapshot *objectSnapshot) {
	for key, value := range snapshot.labels {
		addToKeySet(e.labelKeyIndex, key, snapshot.id)
		addToValueIndex(e.labelValueIndex, key, value, snapshot.id)
	}
	for path, value := range snapshot.fields {
		addToKeySet(e.fieldPathIndex, path, snapshot.id)
		addToValueIndex(e.fieldValueIndex, path, value, snapshot.id)
	}
}

func (e *Engine) unindexObjectLocked(snapshot *objectSnapshot) {
	for key, value := range snapshot.labels {
		removeFromKeySet(e.labelKeyIndex, key, snapshot.id)
		removeFromValueIndex(e.labelValueIndex, key, value, snapshot.id)
	}
	for path, value := range snapshot.fields {
		removeFromKeySet(e.fieldPathIndex, path, snapshot.id)
		removeFromValueIndex(e.fieldValueIndex, path, value, snapshot.id)
	}
}

func addToKeySet(index map[string]stringSet, key, id string) {
	set := index[key]
	if set == nil {
		set = newStringSet()
		index[key] = set
	}
	set.add(id)
}

func removeFromKeySet(index map[string]stringSet, key, id string) {
	set := index[key]
	if set == nil {
		return
	}
	set.remove(id)
	if len(set) == 0 {
		delete(index, key)
	}
}

func addToValueIndex(index map[string]map[string]stringSet, key, value, id string) {
	values := index[key]
	if values == nil {
		values = make(map[string]stringSet)
		index[key] = values
	}
	addToKeySet(values, value, id)
}

func removeFromValueIndex(index map[string]map[string]stringSet, key, value, id string) {
	values := index[key]
	if values == nil {
		return
	}
	removeFromKeySet(values, value, id)
	if len(values) == 0 {
		delete(index, key)
	}
}

func addStringSet(destination stringSet, source stringSet) {
	for id := range source {
		destination.add(id)
	}
}

func sortEventsBySubscription(events []Event, deliveries []eventDelivery) {
	sort.Slice(events, func(i, j int) bool {
		if events[i].SubscriptionID != events[j].SubscriptionID {
			return events[i].SubscriptionID < events[j].SubscriptionID
		}
		return events[i].ObjectID < events[j].ObjectID
	})
	sort.Slice(deliveries, func(i, j int) bool {
		return deliveries[i].event.SubscriptionID < deliveries[j].event.SubscriptionID
	})
}

func choosePrimaryLabelKey(selector *Selector) string {
	if selector == nil || selector.Label == nil {
		return ""
	}
	fallback := ""
	for i := range selector.Label.Requirements {
		requirement := selector.Label.Requirements[i]
		key := requirement.Key.String()
		if fallback == "" {
			fallback = key
		}
		switch requirement.Operator {
		case LabelOpEqual, LabelOpDoubleEqual, LabelOpIn, LabelOpExists:
			return key
		}
	}
	return fallback
}

func choosePrimaryFieldPath(selector *Selector) string {
	if selector == nil || selector.Field == nil {
		return ""
	}
	fallback := ""
	for i := range selector.Field.Requirements {
		requirement := selector.Field.Requirements[i]
		if fallback == "" {
			fallback = requirement.Path
		}
		if requirement.Operator == FieldOpEqual || requirement.Operator == FieldOpDoubleEqual {
			return requirement.Path
		}
	}
	return fallback
}

func isBroadSelector(selector *Selector) bool {
	if selector == nil || selector.IsEmpty() {
		return true
	}
	for i := range selector.Label.Requirements {
		switch selector.Label.Requirements[i].Operator {
		case LabelOpEqual, LabelOpDoubleEqual, LabelOpIn, LabelOpExists:
			return false
		}
	}
	for i := range selector.Field.Requirements {
		if selector.Field.Requirements[i].Operator == FieldOpEqual ||
			selector.Field.Requirements[i].Operator == FieldOpDoubleEqual {
			return false
		}
	}
	return true
}
