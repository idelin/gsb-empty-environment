package selectorindex_test

import (
	"fmt"
	"math/rand"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-de41e7bc96/selectorindex"
)

func TestWatchHighFrequencyLabelMutationRouting(t *testing.T) {
	t.Parallel()

	const objectCount = 4000
	const groupCount = 50
	const watchersPerGroup = 40
	const mutationCount = 10000

	rng := rand.New(rand.NewSource(20261205))
	engine := selectorindex.NewEngine()

	var handlerMu sync.Mutex
	handlerCounts := make(map[selectorindex.EventType]int)
	handler := func(event selectorindex.Event) {
		handlerMu.Lock()
		handlerCounts[event.Type]++
		handlerMu.Unlock()
	}

	for group := 0; group < groupCount; group++ {
		selector := selectorindex.MustParseSelector(fmt.Sprintf("app=app-%d", group), "")
		for replica := 0; replica < watchersPerGroup; replica++ {
			id := fmt.Sprintf("w-%02d-%02d", group, replica)
			if err := engine.Subscribe(id, selector, handler); err != nil {
				t.Fatalf("Subscribe(%s): %v", id, err)
			}
		}
	}

	currentGroup := make([]int, objectCount)
	for i := 0; i < objectCount; i++ {
		currentGroup[i] = i % groupCount
		object := selectorindex.NewFlatObject(
			fmt.Sprintf("obj-%04d", i),
			map[string]string{"app": fmt.Sprintf("app-%d", currentGroup[i]), "zone": "cn-1"},
			nil,
		)
		events, err := engine.UpsertObject(object)
		if err != nil {
			t.Fatalf("initial UpsertObject(%d): %v", i, err)
		}
		if len(events) != watchersPerGroup {
			t.Fatalf("initial events for object %d = %d, want %d", i, len(events), watchersPerGroup)
		}
	}

	handlerMu.Lock()
	initialCounts := map[selectorindex.EventType]int{}
	for eventType, count := range handlerCounts {
		initialCounts[eventType] = count
	}
	handlerMu.Unlock()
	if initialCounts[selectorindex.EventAdded] != objectCount*watchersPerGroup {
		t.Fatalf("initial ADDED handler count = %d, want %d", initialCounts[selectorindex.EventAdded], objectCount*watchersPerGroup)
	}

	var expectedAdded, expectedModified, expectedDeleted int
	start := time.Now()
	for step := 0; step < mutationCount; step++ {
		objectIndex := rng.Intn(objectCount)
		objectID := fmt.Sprintf("obj-%04d", objectIndex)
		oldGroup := currentGroup[objectIndex]
		newGroup := oldGroup
		if rng.Intn(4) == 0 {
			newGroup = rng.Intn(groupCount)
		}

		object := selectorindex.NewFlatObject(objectID, map[string]string{
			"app":      fmt.Sprintf("app-%d", newGroup),
			"zone":     "cn-1",
			"revision": fmt.Sprintf("rev-%d", step),
		}, nil)
		events, err := engine.UpsertObject(object)
		if err != nil {
			t.Fatalf("mutation step %d: %v", step, err)
		}

		want := make(map[string]selectorindex.EventType, watchersPerGroup*2)
		if newGroup == oldGroup {
			for replica := 0; replica < watchersPerGroup; replica++ {
				subscriptionID := fmt.Sprintf("w-%02d-%02d", oldGroup, replica)
				want[eventKey(subscriptionID, objectID)] = selectorindex.EventModified
				expectedModified++
			}
		} else {
			for replica := 0; replica < watchersPerGroup; replica++ {
				oldID := fmt.Sprintf("w-%02d-%02d", oldGroup, replica)
				newID := fmt.Sprintf("w-%02d-%02d", newGroup, replica)
				want[eventKey(oldID, objectID)] = selectorindex.EventDeleted
				want[eventKey(newID, objectID)] = selectorindex.EventAdded
				expectedDeleted++
				expectedAdded++
			}
		}
		assertEventTypes(t, events, want)

		currentGroup[objectIndex] = newGroup
	}
	elapsed := time.Since(start)

	handlerMu.Lock()
	actualAdded := handlerCounts[selectorindex.EventAdded] - initialCounts[selectorindex.EventAdded]
	actualModified := handlerCounts[selectorindex.EventModified] - initialCounts[selectorindex.EventModified]
	actualDeleted := handlerCounts[selectorindex.EventDeleted] - initialCounts[selectorindex.EventDeleted]
	handlerMu.Unlock()
	if actualAdded != expectedAdded || actualModified != expectedModified || actualDeleted != expectedDeleted {
		t.Fatalf("handler delta counts added=%d/%d modified=%d/%d deleted=%d/%d",
			actualAdded, expectedAdded, actualModified, expectedModified, actualDeleted, expectedDeleted)
	}

	stats := engine.Stats()
	if stats.Objects != objectCount || stats.Subscriptions != groupCount*watchersPerGroup {
		t.Fatalf("unexpected stats after churn: %#v", stats)
	}
	if stats.ActiveMatchRelations != objectCount*watchersPerGroup {
		t.Fatalf("active relations = %d, want %d", stats.ActiveMatchRelations, objectCount*watchersPerGroup)
	}

	groupObjectCounts := make([]int, groupCount)
	for _, group := range currentGroup {
		groupObjectCounts[group]++
	}
	for group, wantCount := range groupObjectCounts {
		selector := selectorindex.MustParseSelector(fmt.Sprintf("app=app-%d", group), "")
		ids := engine.QueryIDs(selector)
		if len(ids) != wantCount {
			t.Fatalf("group %d index count = %d, want %d", group, len(ids), wantCount)
		}
	}

	t.Logf("routed %d mutations across %d subscriptions/%d objects in %s (%.2f us/mutation)",
		mutationCount, groupCount*watchersPerGroup, objectCount, elapsed,
		float64(elapsed.Microseconds())/float64(mutationCount))
}
