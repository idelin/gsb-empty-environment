package selectorindex_test

import (
	"errors"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-de41e7bc96/selectorindex"
)

func mustSubscribe(t *testing.T, engine *selectorindex.Engine, id, labelExpression, fieldExpression string, handler selectorindex.EventHandler) {
	t.Helper()
	selector := selectorindex.MustParseSelector(labelExpression, fieldExpression)
	if err := engine.Subscribe(id, selector, handler); err != nil {
		t.Fatalf("Subscribe(%s) error = %v", id, err)
	}
}

func eventKey(subscriptionID, objectID string) string {
	return subscriptionID + "\x00" + objectID
}

func assertEventTypes(t *testing.T, events []selectorindex.Event, want map[string]selectorindex.EventType) {
	t.Helper()
	got := make(map[string]selectorindex.EventType, len(events))
	for _, event := range events {
		key := eventKey(event.SubscriptionID, event.ObjectID)
		if previous, exists := got[key]; exists {
			t.Fatalf("duplicate event for %s: %s then %s", key, previous, event.Type)
		}
		got[key] = event.Type
	}
	if len(got) != len(want) {
		t.Fatalf("event count = %d, want %d; got=%v want=%v", len(got), len(want), got, want)
	}
	for key, wantType := range want {
		gotType, ok := got[key]
		if !ok {
			t.Errorf("missing event %s=%s; got=%v", key, wantType, got)
			continue
		}
		if gotType != wantType {
			t.Errorf("event %s type = %s, want %s", key, gotType, wantType)
		}
	}
	for key, gotType := range got {
		if _, ok := want[key]; !ok {
			t.Errorf("unexpected event %s=%s", key, gotType)
		}
	}
}

func TestEngineQueryThroughInvertedIndexes(t *testing.T) {
	t.Parallel()

	engine := selectorindex.NewEngine()
	objects := []*selectorindex.Object{
		selectorindex.NewFlatObject("o1", map[string]string{
			"app": "web", "tier": "front", "env": "prod",
		}, map[string]string{"status.phase": "Running", "spec.nodeName": "node-1"}),
		selectorindex.NewFlatObject("o2", map[string]string{
			"app": "web", "tier": "back", "env": "dev",
		}, map[string]string{"status.phase": "Running", "spec.nodeName": "node-2"}),
		selectorindex.NewFlatObject("o3", map[string]string{
			"app": "api", "tier": "front", "env": "test",
		}, map[string]string{"status.phase": "Pending", "spec.nodeName": "node-1"}),
		selectorindex.NewFlatObject("o4", map[string]string{
			"app": "web", "tier": "front", "env": "prod", "deprecated": "true",
		}, map[string]string{"status.phase": "Running", "spec.nodeName": "node-3"}),
		selectorindex.NewFlatObject("o5", nil, nil),
	}
	for _, object := range objects {
		if _, err := engine.UpsertObject(object); err != nil {
			t.Fatalf("UpsertObject(%s) error = %v", object.ID, err)
		}
	}

	selector := selectorindex.MustParseSelector(
		"app=web,tier in (front,back),!deprecated",
		"status.phase=Running",
	)
	if got := engine.QueryIDs(selector); len(got) != 2 || got[0] != "o1" || got[1] != "o2" {
		t.Fatalf("QueryIDs() = %v, want [o1 o2]", got)
	}

	if got := engine.QueryIDs(selectorindex.MustParseSelector("", "")); len(got) != 5 {
		t.Fatalf("empty selector query = %v, want all 5 objects", got)
	}
	if got := engine.QueryIDs(selectorindex.MustParseSelector("!env", "")); len(got) != 1 || got[0] != "o5" {
		t.Fatalf("negative-only query = %v, want [o5]", got)
	}
	if got := engine.QueryIDs(selectorindex.MustParseSelector("env=prod,env!=prod", "")); len(got) != 0 {
		t.Fatalf("contradictory query = %v, want empty", got)
	}

	returned := engine.Query(selector)
	if len(returned) != 2 || returned[0].ID != "o1" {
		t.Fatalf("Query() returned %#v", returned)
	}
	returned[0].Labels["app"] = "mutated-by-caller"
	if stored, ok := engine.GetObject("o1"); !ok || stored.Labels["app"] != "web" {
		t.Fatalf("engine must return defensive clones, got %#v ok=%v", stored, ok)
	}

	stats := engine.Stats()
	if stats.Objects != 5 || stats.LabelKeys == 0 || stats.FieldPaths == 0 {
		t.Fatalf("unexpected stats: %#v", stats)
	}
}

func TestRouterIncrementalTransitionClassification(t *testing.T) {
	t.Parallel()

	engine := selectorindex.NewEngine()
	var handlerMu sync.Mutex
	handlerEvents := make([]selectorindex.Event, 0)
	handler := func(event selectorindex.Event) {
		handlerMu.Lock()
		defer handlerMu.Unlock()
		handlerEvents = append(handlerEvents, event)
	}
	mustSubscribe(t, engine, "positive", "app=web", "status.phase=Running", handler)
	mustSubscribe(t, engine, "negative", "!deprecated", "", handler)
	mustSubscribe(t, engine, "all", "", "", handler)

	object := selectorindex.NewFlatObject("obj-1",
		map[string]string{"app": "web"},
		map[string]string{"status.phase": "Pending"},
	)
	events, err := engine.UpsertObject(object)
	if err != nil {
		t.Fatal(err)
	}
	assertEventTypes(t, events, map[string]selectorindex.EventType{
		eventKey("negative", "obj-1"): selectorindex.EventAdded,
		eventKey("all", "obj-1"):      selectorindex.EventAdded,
	})

	object = selectorindex.NewFlatObject("obj-1",
		map[string]string{"app": "web"},
		map[string]string{"status.phase": "Running"},
	)
	events, err = engine.UpsertObject(object)
	if err != nil {
		t.Fatal(err)
	}
	assertEventTypes(t, events, map[string]selectorindex.EventType{
		eventKey("positive", "obj-1"): selectorindex.EventAdded,
		eventKey("negative", "obj-1"): selectorindex.EventModified,
		eventKey("all", "obj-1"):      selectorindex.EventModified,
	})

	object = selectorindex.NewFlatObject("obj-1",
		map[string]string{"app": "web", "deprecated": "true"},
		map[string]string{"status.phase": "Running"},
	)
	events, err = engine.UpsertObject(object)
	if err != nil {
		t.Fatal(err)
	}
	assertEventTypes(t, events, map[string]selectorindex.EventType{
		eventKey("positive", "obj-1"): selectorindex.EventModified,
		eventKey("negative", "obj-1"): selectorindex.EventDeleted,
		eventKey("all", "obj-1"):      selectorindex.EventModified,
	})

	object = selectorindex.NewFlatObject("obj-1",
		map[string]string{"app": "web", "deprecated": "true"},
		map[string]string{"status.phase": "Failed"},
	)
	events, err = engine.UpsertObject(object)
	if err != nil {
		t.Fatal(err)
	}
	assertEventTypes(t, events, map[string]selectorindex.EventType{
		eventKey("positive", "obj-1"): selectorindex.EventDeleted,
		eventKey("all", "obj-1"):      selectorindex.EventModified,
	})

	events, err = engine.DeleteObject("obj-1")
	if err != nil {
		t.Fatal(err)
	}
	assertEventTypes(t, events, map[string]selectorindex.EventType{
		eventKey("all", "obj-1"): selectorindex.EventDeleted,
	})

	if stats := engine.Stats(); stats.ActiveMatchRelations != 0 || stats.Objects != 0 {
		t.Fatalf("state not cleaned after delete: %#v", stats)
	}

	handlerMu.Lock()
	handlerCount := len(handlerEvents)
	handlerMu.Unlock()
	if want := 2 + 3 + 3 + 2 + 1; handlerCount != want {
		t.Fatalf("handler received %d events, want %d", handlerCount, want)
	}
}

func TestWatchChannelAndUnsubscribe(t *testing.T) {
	t.Parallel()

	engine := selectorindex.NewEngine()
	watch, err := engine.Watch("watch-1", selectorindex.MustParseSelector("app=web", ""), 8)
	if err != nil {
		t.Fatalf("Watch() error = %v", err)
	}

	events, err := engine.UpsertObject(selectorindex.NewFlatObject("watch-obj", map[string]string{"app": "web"}, nil))
	if err != nil {
		t.Fatal(err)
	}
	if len(events) != 1 || events[0].Type != selectorindex.EventAdded {
		t.Fatalf("Upsert events = %#v", events)
	}

	select {
	case event := <-watch.Events():
		if event.Type != selectorindex.EventAdded || event.SubscriptionID != "watch-1" {
			t.Fatalf("unexpected channel event: %#v", event)
		}
	case <-time.After(time.Second):
		t.Fatal("timed out waiting for Watch event")
	}

	if err := watch.Close(); err != nil {
		t.Fatalf("Watch.Close() error = %v", err)
	}
	if err := engine.Unsubscribe("watch-1"); !errors.Is(err, selectorindex.ErrSubscriptionNotFound) {
		t.Fatalf("second Unsubscribe error = %v, want ErrSubscriptionNotFound", err)
	}

	events, err = engine.UpsertObject(selectorindex.NewFlatObject("other", map[string]string{"app": "web"}, nil))
	if err != nil {
		t.Fatal(err)
	}
	if len(events) != 0 {
		t.Fatalf("events after unsubscribe = %#v", events)
	}
}

func TestEngineValidationAndDuplicateSubscription(t *testing.T) {
	t.Parallel()

	engine := selectorindex.NewEngine()
	if err := engine.Subscribe("", nil, nil); err == nil {
		t.Fatal("empty subscription ID should fail")
	}
	selector := selectorindex.MustParseSelector("app=web", "")
	if err := engine.Subscribe("dup", selector, nil); err != nil {
		t.Fatal(err)
	}
	if err := engine.Subscribe("dup", selector, nil); !errors.Is(err, selectorindex.ErrSubscriptionExists) {
		t.Fatalf("duplicate subscription error = %v", err)
	}
	if _, err := engine.UpsertObject(nil); err == nil {
		t.Fatal("nil object should fail")
	}
	if _, err := engine.UpsertObject(&selectorindex.Object{ID: ""}); err == nil {
		t.Fatal("empty object ID should fail")
	}
	if _, err := engine.DeleteObject("missing"); !errors.Is(err, selectorindex.ErrObjectNotFound) {
		t.Fatalf("DeleteObject missing error = %v", err)
	}
}

func TestSubscribeReplayCurrent(t *testing.T) {
	t.Parallel()

	engine := selectorindex.NewEngine()
	if _, err := engine.UpsertObject(selectorindex.NewFlatObject("existing", map[string]string{"app": "web"}, nil)); err != nil {
		t.Fatal(err)
	}

	var replayed []selectorindex.Event
	err := engine.Subscribe("replay", selectorindex.MustParseSelector("app=web", ""), func(event selectorindex.Event) {
		replayed = append(replayed, event)
	}, selectorindex.WithReplayCurrent())
	if err != nil {
		t.Fatal(err)
	}
	if len(replayed) != 1 || replayed[0].Type != selectorindex.EventAdded || replayed[0].ObjectID != "existing" {
		t.Fatalf("replay events = %#v", replayed)
	}

	events, err := engine.UpsertObject(selectorindex.NewFlatObject("existing", map[string]string{"app": "web", "revision": "2"}, nil))
	if err != nil {
		t.Fatal(err)
	}
	if len(events) != 1 || events[0].Type != selectorindex.EventModified {
		t.Fatalf("after replay update events = %#v", events)
	}
}

func TestSubscriptionSelectorIsCopiedAndRoutingIndexExposed(t *testing.T) {
	t.Parallel()

	engine := selectorindex.NewEngine()
	selector := selectorindex.MustParseSelector("app=web", "status.phase=Running")
	if err := engine.Subscribe("copied", selector, nil); err != nil {
		t.Fatal(err)
	}

	selector.Label.Requirements[0].Values[0] = "mutated"
	selector.Field.Requirements[0].Value = "Mutated"

	routed := engine.RoutingSubscriptionIDs("app")
	if len(routed) != 1 || routed[0] != "copied" {
		t.Fatalf("RoutingSubscriptionIDs(app) = %v", routed)
	}

	events, err := engine.UpsertObject(selectorindex.NewFlatObject(
		"obj",
		map[string]string{"app": "web"},
		map[string]string{"status.phase": "Running"},
	))
	if err != nil {
		t.Fatal(err)
	}
	if len(events) != 1 || events[0].Type != selectorindex.EventAdded || events[0].SubscriptionID != "copied" {
		t.Fatalf("cloned subscription should retain original selector: %#v", events)
	}
}
