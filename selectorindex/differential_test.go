package selectorindex_test

import (
	"fmt"
	"math/rand"
	"reflect"
	"sort"
	"testing"

	"prescreen.local/ps-de41e7bc96/selectorindex"
)

type differentialObject struct {
	id     string
	labels map[string]string
	fields map[string]string
}

type differentialSubscription struct {
	id       string
	selector *selectorindex.Selector
}

type differentialEventKey struct {
	subscriptionID string
	objectID       string
}

func TestDifferentialRoutingAgainstLinearOracle(t *testing.T) {
	t.Parallel()

	rng := rand.New(rand.NewSource(4797620261205))
	engine := selectorindex.NewEngine()

	labelExpressions := []string{
		"",
		"app",
		"!app",
		"app=web",
		"app=api",
		"app==web",
		"app!=web",
		"app!=api",
		"tier in (frontend,backend)",
		"tier in (frontend)",
		"tier notin (frontend)",
		"env=prod",
		"env!=prod",
		"env in (prod,dev)",
		"env notin (dev)",
		"team in (core,edge)",
		"!deprecated",
		"deprecated",
		"example.com/zone=cn-1",
		"special.io/key in (v1,v2)",
		"env=prod,env!=prod",
		"tier in (a),tier notin (a)",
		"app=web,app=api",
		"k in (a,b),k!=a,k!=b",
		"!missing,missing",
		"app=web,tier in (frontend,backend)",
		"!app,env=prod",
		"app notin (api,worker),tier in (frontend,backend)",
	}
	fieldExpressions := []string{
		"",
		"status.phase=Running",
		"status.phase!=Failed",
		"status.phase==Pending",
		"spec.nodeName=node-1",
		"spec.nodeName!=node-1",
		"metadata.namespace=default",
		"status.phase=Running,spec.nodeName!=node-1",
	}

	subscriptions := make([]*differentialSubscription, 0, 72)
	for i := 0; i < 72; i++ {
		labelExpression := labelExpressions[rng.Intn(len(labelExpressions))]
		fieldExpression := fieldExpressions[rng.Intn(len(fieldExpressions))]
		selector, err := selectorindex.ParseSelector(labelExpression, fieldExpression)
		if err != nil {
			t.Fatalf("invalid fixture selector %q + %q: %v", labelExpression, fieldExpression, err)
		}
		id := fmt.Sprintf("sub-%03d", i)
		if err := engine.Subscribe(id, selector, nil); err != nil {
			t.Fatalf("Subscribe(%s): %v", id, err)
		}
		subscriptions = append(subscriptions, &differentialSubscription{id: id, selector: selector})
	}

	objects := make(map[string]*differentialObject, 128)
	for i := 0; i < 100; i++ {
		object := randomDifferentialObject(rng, fmt.Sprintf("obj-%04d", i))
		objects[object.id] = object
		events, err := engine.UpsertObject(selectorindex.NewFlatObject(object.id, object.labels, object.fields))
		if err != nil {
			t.Fatalf("initial UpsertObject(%s): %v", object.id, err)
		}
		want := expectedDifferentialEvents(t, subscriptions, nil, object)
		assertDifferentialEvents(t, events, want)
	}
	assertForwardQueriesMatchOracle(t, engine, subscriptions, objects)

	for step := 0; step < 600; step++ {
		if len(objects) > 0 && rng.Intn(5) == 0 {
			id := randomDifferentialObjectID(rng, objects)
			old := objects[id]
			events, err := engine.DeleteObject(id)
			if err != nil {
				t.Fatalf("DeleteObject(%s) step %d: %v", id, step, err)
			}
			want := expectedDifferentialEvents(t, subscriptions, old, nil)
			assertDifferentialEvents(t, events, want)
			delete(objects, id)
		} else {
			id := fmt.Sprintf("obj-%04d", 100+step)
			var old *differentialObject
			if len(objects) > 0 && rng.Intn(10) < 8 {
				id = randomDifferentialObjectID(rng, objects)
				old = objects[id]
			}
			newObject := mutateDifferentialObject(rng, id, old)
			objects[id] = newObject
			events, err := engine.UpsertObject(selectorindex.NewFlatObject(newObject.id, newObject.labels, newObject.fields))
			if err != nil {
				t.Fatalf("UpsertObject(%s) step %d: %v", id, step, err)
			}
			want := expectedDifferentialEvents(t, subscriptions, old, newObject)
			assertDifferentialEvents(t, events, want)
		}

		if step%25 == 0 {
			assertForwardQueriesMatchOracle(t, engine, subscriptions, objects)
		}
	}
	assertForwardQueriesMatchOracle(t, engine, subscriptions, objects)
}

func expectedDifferentialEvents(t *testing.T, subscriptions []*differentialSubscription, oldObject, newObject *differentialObject) map[differentialEventKey]selectorindex.EventType {
	t.Helper()
	objectID := ""
	if newObject != nil {
		objectID = newObject.id
	} else if oldObject != nil {
		objectID = oldObject.id
	}

	want := make(map[differentialEventKey]selectorindex.EventType)
	for _, subscription := range subscriptions {
		var oldMatches, newMatches bool
		if oldObject != nil {
			oldMatches = linearOracleMatches(t, subscription.selector, oldObject.labels, oldObject.fields)
		}
		if newObject != nil {
			newMatches = linearOracleMatches(t, subscription.selector, newObject.labels, newObject.fields)
		}

		var eventType selectorindex.EventType
		emit := false
		switch {
		case oldObject == nil && newObject != nil && newMatches:
			eventType, emit = selectorindex.EventAdded, true
		case oldObject != nil && newObject != nil && !oldMatches && newMatches:
			eventType, emit = selectorindex.EventAdded, true
		case oldObject != nil && newObject != nil && oldMatches && newMatches:
			eventType, emit = selectorindex.EventModified, true
		case oldObject != nil && newObject != nil && oldMatches && !newMatches:
			eventType, emit = selectorindex.EventDeleted, true
		case oldObject != nil && newObject == nil && oldMatches:
			eventType, emit = selectorindex.EventDeleted, true
		}
		if emit {
			want[differentialEventKey{subscription.id, objectID}] = eventType
		}
	}
	return want
}

func assertDifferentialEvents(t *testing.T, events []selectorindex.Event, want map[differentialEventKey]selectorindex.EventType) {
	t.Helper()
	got := make(map[differentialEventKey]selectorindex.EventType, len(events))
	for _, event := range events {
		key := differentialEventKey{event.SubscriptionID, event.ObjectID}
		if previous, exists := got[key]; exists {
			t.Fatalf("duplicate routed event %+v: %s followed by %s", key, previous, event.Type)
		}
		got[key] = event.Type
	}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("routed event mismatch\ngot  = %v\nwant = %v", got, want)
	}
}

func assertForwardQueriesMatchOracle(t *testing.T, engine *selectorindex.Engine, subscriptions []*differentialSubscription, objects map[string]*differentialObject) {
	t.Helper()
	for _, subscription := range subscriptions {
		got := engine.QueryIDs(subscription.selector)
		want := make([]string, 0)
		for id, object := range objects {
			if linearOracleMatches(t, subscription.selector, object.labels, object.fields) {
				want = append(want, id)
			}
		}
		sort.Strings(want)
		if !reflect.DeepEqual(got, want) {
			t.Errorf("QueryIDs(%s) mismatch\ngot  = %v\nwant = %v", subscription.id, got, want)
		}
	}
}

// linearOracleMatches is the independent full linear evaluation used as the
// test truth. It evaluates parsed requirements directly instead of calling
// Selector.Matches or any index path.
func linearOracleMatches(t *testing.T, selector *selectorindex.Selector, labels, fields map[string]string) bool {
	t.Helper()
	if selector == nil {
		return true
	}
	for _, requirement := range selector.Label.Requirements {
		value, exists := labels[requirement.Key.String()]
		switch requirement.Operator {
		case selectorindex.LabelOpEqual, selectorindex.LabelOpDoubleEqual:
			if !exists || value != requirement.Values[0] {
				return false
			}
		case selectorindex.LabelOpNotEqual:
			if !exists || value == requirement.Values[0] {
				return false
			}
		case selectorindex.LabelOpIn:
			if !exists || !linearContains(requirement.Values, value) {
				return false
			}
		case selectorindex.LabelOpNotIn:
			if exists && linearContains(requirement.Values, value) {
				return false
			}
		case selectorindex.LabelOpExists:
			if !exists {
				return false
			}
		case selectorindex.LabelOpDoesNotExist:
			if exists {
				return false
			}
		default:
			t.Fatalf("unknown label operator %q", requirement.Operator)
		}
	}
	for _, requirement := range selector.Field.Requirements {
		value, exists := fields[requirement.Path]
		switch requirement.Operator {
		case selectorindex.FieldOpEqual, selectorindex.FieldOpDoubleEqual:
			if !exists || value != requirement.Value {
				return false
			}
		case selectorindex.FieldOpNotEqual:
			if exists && value == requirement.Value {
				return false
			}
		default:
			t.Fatalf("unknown field operator %q", requirement.Operator)
		}
	}
	return true
}

func linearContains(values []string, wanted string) bool {
	for _, value := range values {
		if value == wanted {
			return true
		}
	}
	return false
}

func randomDifferentialObject(rng *rand.Rand, id string) *differentialObject {
	labels := make(map[string]string)
	for _, key := range []string{"app", "tier", "env", "team", "zone", "deprecated", "special.io/key"} {
		if rng.Intn(2) == 0 {
			labels[key] = randomLabelValue(rng, key)
		}
	}
	if len(labels) == 0 {
		labels["app"] = randomLabelValue(rng, "app")
	}
	fields := make(map[string]string)
	for _, path := range []string{"status.phase", "spec.nodeName", "metadata.namespace"} {
		if rng.Intn(2) == 0 {
			fields[path] = randomFieldValue(rng, path)
		}
	}
	return &differentialObject{id: id, labels: labels, fields: fields}
}

func mutateDifferentialObject(rng *rand.Rand, id string, old *differentialObject) *differentialObject {
	if old == nil {
		return randomDifferentialObject(rng, id)
	}
	labels := make(map[string]string, len(old.labels))
	for key, value := range old.labels {
		labels[key] = value
	}
	fields := make(map[string]string, len(old.fields))
	for path, value := range old.fields {
		fields[path] = value
	}

	switch rng.Intn(7) {
	case 0, 1:
		key := randomLabelKey(rng)
		labels[key] = randomLabelValue(rng, key)
	case 2:
		if len(labels) > 0 {
			key := randomMapKey(rng, labels)
			delete(labels, key)
		}
	case 3, 4:
		path := randomFieldPath(rng)
		fields[path] = randomFieldValue(rng, path)
	case 5:
		if len(fields) > 0 {
			delete(fields, randomMapKey(rng, fields))
		}
	case 6:
		labels["revision"] = fmt.Sprintf("rev-%d", rng.Intn(1_000_000))
	}
	return &differentialObject{id: id, labels: labels, fields: fields}
}

func randomDifferentialObjectID(rng *rand.Rand, objects map[string]*differentialObject) string {
	keys := make([]string, 0, len(objects))
	for id := range objects {
		keys = append(keys, id)
	}
	return keys[rng.Intn(len(keys))]
}

func randomMapKey[V any](rng *rand.Rand, values map[string]V) string {
	keys := make([]string, 0, len(values))
	for key := range values {
		keys = append(keys, key)
	}
	return keys[rng.Intn(len(keys))]
}

func randomLabelKey(rng *rand.Rand) string {
	keys := []string{"app", "tier", "env", "team", "zone", "deprecated", "special.io/key", "revision"}
	return keys[rng.Intn(len(keys))]
}

func randomFieldPath(rng *rand.Rand) string {
	paths := []string{"status.phase", "spec.nodeName", "metadata.namespace"}
	return paths[rng.Intn(len(paths))]
}

func randomLabelValue(rng *rand.Rand, key string) string {
	switch key {
	case "app":
		return []string{"web", "api", "worker", fmt.Sprintf("app-%d", rng.Intn(20))}[rng.Intn(4)]
	case "tier":
		return []string{"frontend", "backend", "stable"}[rng.Intn(3)]
	case "env":
		return []string{"prod", "dev", "test"}[rng.Intn(3)]
	case "team":
		return []string{"core", "edge"}[rng.Intn(2)]
	case "zone":
		return []string{"cn-1", "us-2"}[rng.Intn(2)]
	case "deprecated":
		return []string{"true", "false"}[rng.Intn(2)]
	case "special.io/key":
		return []string{"v1", "v2"}[rng.Intn(2)]
	default:
		return fmt.Sprintf("value-%d", rng.Intn(100))
	}
}

func randomFieldValue(rng *rand.Rand, path string) string {
	switch path {
	case "status.phase":
		return []string{"Running", "Pending", "Failed", "Succeeded"}[rng.Intn(4)]
	case "spec.nodeName":
		return fmt.Sprintf("node-%d", rng.Intn(9)+1)
	case "metadata.namespace":
		return []string{"default", "kube-system", "monitoring"}[rng.Intn(3)]
	default:
		return fmt.Sprintf("field-%d", rng.Intn(100))
	}
}
