package selectorindex_test

import (
	"fmt"
	"sync"
	"testing"

	"prescreen.local/ps-de41e7bc96/selectorindex"
)

func TestEngineConcurrentAccess(t *testing.T) {
	t.Parallel()

	engine := selectorindex.NewEngine()
	for group := 0; group < 5; group++ {
		mustSubscribe(t, engine, fmt.Sprintf("stable-%d", group), fmt.Sprintf("app=app-%d", group), "", nil)
	}

	var wg sync.WaitGroup

	for writer := 0; writer < 8; writer++ {
		wg.Add(1)
		go func(writer int) {
			defer wg.Done()
			for item := 0; item < 100; item++ {
				objectID := fmt.Sprintf("writer-%d-object-%d", writer, item)
				for revision := 0; revision < 5; revision++ {
					group := (writer + item + revision) % 5
					object := selectorindex.NewFlatObject(objectID, map[string]string{
						"app":      fmt.Sprintf("app-%d", group),
						"revision": fmt.Sprintf("rev-%d", revision),
					}, nil)
					if _, err := engine.UpsertObject(object); err != nil {
						t.Errorf("UpsertObject(%s): %v", objectID, err)
						return
					}
				}
				if item%10 == 0 {
					if _, err := engine.DeleteObject(objectID); err != nil {
						t.Errorf("DeleteObject(%s): %v", objectID, err)
					}
				}
			}
		}(writer)
	}

	for reader := 0; reader < 4; reader++ {
		wg.Add(1)
		go func(reader int) {
			defer wg.Done()
			for iteration := 0; iteration < 100; iteration++ {
				selector := selectorindex.MustParseSelector(
					fmt.Sprintf("app=app-%d", iteration%5),
					"",
				)
				if ids := engine.QueryIDs(selector); ids == nil {
					t.Errorf("QueryIDs returned nil")
					return
				}
				if _, ok := engine.GetObject(fmt.Sprintf("writer-%d-object-%d", reader%8, iteration%100)); ok {
					_ = engine.Stats()
				}
			}
		}(reader)
	}

	for churner := 0; churner < 4; churner++ {
		wg.Add(1)
		go func(churner int) {
			defer wg.Done()
			selector := selectorindex.MustParseSelector("app=app-0", "")
			for iteration := 0; iteration < 50; iteration++ {
				id := fmt.Sprintf("churn-%d-%d", churner, iteration)
				if err := engine.Subscribe(id, selector, nil); err != nil {
					t.Errorf("Subscribe(%s): %v", id, err)
					return
				}
				if ids := engine.RoutingSubscriptionIDs("app"); len(ids) == 0 {
					t.Errorf("routing index empty after Subscribe")
					return
				}
				if err := engine.Unsubscribe(id); err != nil {
					t.Errorf("Unsubscribe(%s): %v", id, err)
					return
				}
			}
		}(churner)
	}

	wg.Wait()

	if count := engine.SubscriptionCount(); count != 5 {
		t.Fatalf("subscription count after churn = %d, want 5", count)
	}
	if stats := engine.Stats(); stats.Subscriptions != 5 {
		t.Fatalf("stats subscriptions = %d, want 5", stats.Subscriptions)
	}
}
