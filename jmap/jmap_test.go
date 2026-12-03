package jmap

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"reflect"
	"strings"
	"testing"
)

func mustJSON(t *testing.T, value any) json.RawMessage {
	t.Helper()
	raw, err := json.Marshal(value)
	if err != nil {
		t.Fatalf("marshal test value: %v", err)
	}
	return raw
}

func responseArguments(t *testing.T, response MethodResponse) map[string]any {
	t.Helper()
	arguments, ok := response.Arguments.(map[string]any)
	if !ok {
		t.Fatalf("response %q arguments are %T, want map[string]any: %#v", response.Name, response.Arguments, response.Arguments)
	}
	return arguments
}

func TestResultReferenceCrossMethodChain(t *testing.T) {
	executor := NewExecutor()
	var consumedIDs []string
	var fetchedIDs []string

	executor.Register("catalog/seed", func(_ *CallContext) (any, error) {
		return map[string]any{
			"created": map[string]any{
				"draft-1": map[string]any{"id": "new-1", "name": "First"},
			},
			"list": []any{
				map[string]any{"id": "item-1", "score": 1},
				map[string]any{"id": "item-2", "score": 2},
			},
		}, nil
	})
	executor.Register("catalog/consume", func(ctx *CallContext) (any, error) {
		var args struct {
			IDs       []string  `json:"ids"`
			CreatedID string    `json:"createdId"`
			Scores    []float64 `json:"scores"`
		}
		if err := ctx.DecodeArgs(&args); err != nil {
			return nil, err
		}
		consumedIDs = args.IDs
		return map[string]any{
			"receivedIDs": args.IDs,
			"createdID":   args.CreatedID,
			"scores":      args.Scores,
		}, nil
	})
	executor.Register("catalog/fetch", func(ctx *CallContext) (any, error) {
		var args struct {
			IDs []string `json:"ids"`
		}
		if err := ctx.DecodeArgs(&args); err != nil {
			return nil, err
		}
		fetchedIDs = args.IDs
		return map[string]any{"fetchedIDs": args.IDs}, nil
	})

	request := &Request{MethodCalls: []Call{
		{
			Name:      "catalog/seed",
			Arguments: mustJSON(t, map[string]any{}),
			ID:        "seed",
		},
		{
			Name: "catalog/consume",
			Arguments: mustJSON(t, map[string]any{
				"ids": ResultReference{
					ResultOf: "seed",
					Name:     "catalog/seed",
					Path:     "/list/*/id",
				},
				"createdId": ResultReference{
					ResultOf: "seed",
					Name:     "catalog/seed",
					Path:     "/created/draft-1/id",
				},
				"scores": ResultReference{
					ResultOf: "seed",
					Name:     "catalog/seed",
					Path:     "/list/*/score",
				},
			}),
			ID: "consume",
		},
		{
			Name: "catalog/fetch",
			Arguments: mustJSON(t, map[string]any{
				"ids": ResultReference{
					ResultOf: "consume",
					Name:     "catalog/consume",
					Path:     "/receivedIDs",
				},
			}),
			ID: "fetch",
		},
	}}

	responses := executor.Execute(context.Background(), request)
	if len(responses) != 3 {
		t.Fatalf("len(responses) = %d, want 3", len(responses))
	}
	if responses[1].Name != "catalog/consume" || responses[2].Name != "catalog/fetch" {
		t.Fatalf("unexpected response names: %q, %q", responses[1].Name, responses[2].Name)
	}

	if want := []string{"item-1", "item-2"}; !reflect.DeepEqual(consumedIDs, want) {
		t.Fatalf("consumedIDs = %#v, want %#v", consumedIDs, want)
	}
	if want := []string{"item-1", "item-2"}; !reflect.DeepEqual(fetchedIDs, want) {
		t.Fatalf("fetchedIDs = %#v, want %#v", fetchedIDs, want)
	}

	consumeArgs := responseArguments(t, responses[1])
	receivedIDs, ok := consumeArgs["receivedIDs"].([]any)
	if !ok || len(receivedIDs) != 2 || receivedIDs[0] != "item-1" || receivedIDs[1] != "item-2" {
		t.Fatalf("wildcard ids = %#v", consumeArgs["receivedIDs"])
	}
	if consumeArgs["createdID"] != "new-1" {
		t.Fatalf("nested object pointer = %#v, want new-1", consumeArgs["createdID"])
	}
	scores, ok := consumeArgs["scores"].([]any)
	if !ok || len(scores) != 2 || scores[0] != float64(1) || scores[1] != float64(2) {
		t.Fatalf("wildcard scores = %#v", consumeArgs["scores"])
	}

	fetchArgs := responseArguments(t, responses[2])
	fetchedResponseIDs, ok := fetchArgs["fetchedIDs"].([]any)
	if !ok || len(fetchedResponseIDs) != 2 {
		t.Fatalf("chained reference ids = %#v", fetchArgs["fetchedIDs"])
	}
}

func TestResultReferenceFailuresAndPointerEdgeCases(t *testing.T) {
	executor := NewExecutor()
	consumeCalls := 0

	executor.Register("catalog/broken", func(_ *CallContext) (any, error) {
		return nil, NewProtocolError(ErrorServerFail, "expected handler failure")
	})
	executor.Register("catalog/consume", func(_ *CallContext) (any, error) {
		consumeCalls++
		return map[string]any{"ok": true}, nil
	})
	executor.Register("catalog/ok", func(_ *CallContext) (any, error) {
		return map[string]any{"ids": []string{"future-id"}}, nil
	})

	request := &Request{MethodCalls: []Call{
		{Name: "catalog/broken", Arguments: mustJSON(t, map[string]any{}), ID: "broken"},
		{
			Name: "catalog/consume",
			Arguments: mustJSON(t, map[string]any{
				"ids": ResultReference{ResultOf: "broken", Path: "/ids"},
			}),
			ID: "after-failed",
		},
		{
			Name: "catalog/consume",
			Arguments: mustJSON(t, map[string]any{
				"ids": ResultReference{ResultOf: "missing", Path: "/ids"},
			}),
			ID: "missing-ref",
		},
		{
			Name: "catalog/consume",
			Arguments: mustJSON(t, map[string]any{
				"ids": ResultReference{ResultOf: "future", Path: "/ids"},
			}),
			ID: "future-ref",
		},
		{Name: "catalog/ok", Arguments: mustJSON(t, map[string]any{}), ID: "future"},
	}}

	responses := executor.Execute(context.Background(), request)
	if responses[0].Name != "error" {
		t.Fatalf("failed call response name = %q, want error", responses[0].Name)
	}
	if args := responseArguments(t, responses[0]); args["type"] != ErrorServerFail {
		t.Fatalf("first error type = %v", args["type"])
	}

	for index := 1; index <= 3; index++ {
		response := responses[index]
		if response.Name != "error" {
			t.Fatalf("call %d response = %#v, want error", index, response)
		}
		args := responseArguments(t, response)
		if args["type"] != ErrorInvalidResultReference {
			t.Fatalf("call %d error type = %v, want %s; description=%v",
				index, args["type"], ErrorInvalidResultReference, args["description"])
		}
	}
	if consumeCalls != 0 {
		t.Fatalf("consume handler ran %d times despite unresolved references", consumeCalls)
	}
	if responses[4].Name != "catalog/ok" {
		t.Fatalf("later independent call failed: %#v", responses[4])
	}

	root := map[string]any{
		"items": []any{
			map[string]any{"id": "a"},
			map[string]any{"id": "b"},
		},
		"escaped": map[string]any{"a/b": "pointer-unescaped"},
	}
	got, err := ExtractJSONPointer(root, "/items/*/id")
	if err != nil {
		t.Fatal(err)
	}
	if want := []any{"a", "b"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("wildcard pointer = %#v, want %#v", got, want)
	}
	escaped, err := ExtractJSONPointer(root, "/escaped/a~1b")
	if err != nil {
		t.Fatal(err)
	}
	if escaped != "pointer-unescaped" {
		t.Fatalf("escaped pointer = %q", escaped)
	}
	if _, err := ExtractJSONPointer(root, "/items/5/id"); err == nil {
		t.Fatal("expected out-of-range pointer error")
	}

	wrappedRoot := map[string]any{
		"ids": map[string]any{
			"#backref": map[string]any{
				"resultOf": "r",
				"path":     "/value",
			},
		},
	}
	resolved, err := ResolveReferences(wrappedRoot, []MethodResponse{{
		Name:      "demo",
		Arguments: map[string]any{"value": "ok"},
		CallID:    "r",
	}})
	if err != nil {
		t.Fatal(err)
	}
	if resolved.(map[string]any)["ids"] != "ok" {
		t.Fatalf("#backref wrapper resolution = %#v", resolved)
	}

	compactRoot := map[string]any{"ids": "#backref:r:/value"}
	compact, err := ResolveReferences(compactRoot, []MethodResponse{{
		Name:      "demo",
		Arguments: map[string]any{"value": "ok"},
		CallID:    "r",
	}})
	if err != nil {
		t.Fatal(err)
	}
	if compact.(map[string]any)["ids"] != "ok" {
		t.Fatalf("compact #backref string resolution = %#v", compact)
	}
}

func TestRFCScopedHashArgumentReferenceAndConflict(t *testing.T) {
	executor := NewExecutor()
	consumeCalls := 0

	executor.Register("demo/seed", func(_ *CallContext) (any, error) {
		return map[string]any{"ids": []string{"x", "y"}}, nil
	})
	executor.Register("demo/consume", func(ctx *CallContext) (any, error) {
		var args struct {
			IDs []string `json:"ids"`
		}
		if err := ctx.DecodeArgs(&args); err != nil {
			return nil, err
		}
		consumeCalls++
		return map[string]any{"ids": args.IDs}, nil
	})

	request := &Request{MethodCalls: []Call{
		{Name: "demo/seed", Arguments: mustJSON(t, map[string]any{}), ID: "seed"},
		{
			Name: "demo/consume",
			ID:   "hash-reference",
			Arguments: mustJSON(t, map[string]any{
				"#ids": ResultReference{ResultOf: "seed", Name: "demo/seed", Path: "/ids"},
			}),
		},
		{
			Name: "demo/consume",
			ID:   "hash-conflict",
			Arguments: mustJSON(t, map[string]any{
				"ids":  []string{"normal"},
				"#ids": ResultReference{ResultOf: "seed", Name: "demo/seed", Path: "/ids"},
			}),
		},
	}}

	responses := executor.Execute(context.Background(), request)
	if len(responses) != 3 {
		t.Fatalf("responses = %d", len(responses))
	}
	if responses[1].Name != "demo/consume" {
		t.Fatalf("hash-prefixed reference response = %#v", responses[1])
	}
	hashArgs := responseArguments(t, responses[1])
	if ids := hashArgs["ids"].([]any); len(ids) != 2 || ids[0] != "x" || ids[1] != "y" {
		t.Fatalf("stripped #ids argument = %#v", hashArgs["ids"])
	}
	if responses[2].Name != "error" || responses[2].CallID != "hash-conflict" {
		t.Fatalf("conflict response = %#v", responses[2])
	}
	conflictArgs := responseArguments(t, responses[2])
	if conflictArgs["type"] != ErrorInvalidArguments {
		t.Fatalf("conflict error = %#v", conflictArgs)
	}
	if consumeCalls != 1 {
		t.Fatalf("consume calls = %d, want only successful hash reference call", consumeCalls)
	}
}

func TestChangeWindowTruncationAndMaxChangesPaging(t *testing.T) {
	engine := NewEngine(WithHistoryDepth(4))
	const accountID = "changes-account"
	const dataType = "Email"

	mutations := []struct {
		id   string
		op   Op
		data Record
	}{
		{"e1", OpCreate, Record{"kind": "email"}},
		{"e2", OpCreate, Record{"kind": "email"}},
		{"e1", OpUpdate, Record{"read": true}},
		{"e3", OpCreate, Record{"kind": "email"}},
		{"e2", OpDestroy, nil},
		{"e3", OpUpdate, Record{"read": true}},
	}

	var firstState string
	for index, mutation := range mutations {
		event, err := engine.Apply(accountID, dataType, mutation.op, mutation.id, mutation.data)
		if err != nil {
			t.Fatalf("mutation %d: %v", index, err)
		}
		if index == 0 {
			firstState = EncodeState(event.Seq)
		}
	}
	if firstState != "1" {
		t.Fatalf("first state = %q, want 1", firstState)
	}

	_, err := engine.Changes(ChangesRequest{
		AccountID:  accountID,
		Type:       dataType,
		SinceState: firstState,
	})
	var protocolErr *ProtocolError
	if !errors.As(err, &protocolErr) {
		t.Fatalf("expected ProtocolError, got %T: %v", err, err)
	}
	if protocolErr.Type != ErrorCannotCalculateChanges {
		t.Fatalf("error type = %q, want %q", protocolErr.Type, ErrorCannotCalculateChanges)
	}
	if !strings.Contains(protocolErr.Description, "full resynchronization") {
		t.Fatalf("error description should direct full resync: %q", protocolErr.Description)
	}

	window, err := engine.Changes(ChangesRequest{
		AccountID:  accountID,
		Type:       dataType,
		SinceState: "2",
	})
	if err != nil {
		t.Fatalf("boundary cursor should remain resumable: %v", err)
	}
	if window.OldState != "2" || window.NewState != "6" || window.HasMoreChanges {
		t.Fatalf("unexpected window cursor: %+v", window)
	}
	if want := []string{"e1", "e3", "e2", "e3"}; !reflect.DeepEqual(window.Changed, want) {
		t.Fatalf("Changed = %#v, want %#v", window.Changed, want)
	}
	if want := []string{"e3"}; !reflect.DeepEqual(window.Created, want) {
		t.Fatalf("Created = %#v, want %#v", window.Created, want)
	}
	if want := []string{"e1", "e3"}; !reflect.DeepEqual(window.Updated, want) {
		t.Fatalf("Updated = %#v, want %#v", window.Updated, want)
	}
	if want := []string{"e2"}; !reflect.DeepEqual(window.Destroyed, want) {
		t.Fatalf("Destroyed = %#v, want %#v", window.Destroyed, want)
	}

	pageOne, err := engine.Changes(ChangesRequest{
		AccountID:  accountID,
		Type:       dataType,
		SinceState: "2",
		MaxChanges: 2,
	})
	if err != nil {
		t.Fatal(err)
	}
	if !pageOne.HasMoreChanges || pageOne.NewState != "4" {
		t.Fatalf("page one cursor = %+v", pageOne)
	}
	if want := []string{"e1", "e3"}; !reflect.DeepEqual(pageOne.Changed, want) {
		t.Fatalf("page one Changed = %#v", pageOne.Changed)
	}
	if want := []string{"e3"}; !reflect.DeepEqual(pageOne.Created, want) {
		t.Fatalf("page one Created = %#v", pageOne.Created)
	}
	if want := []string{"e1"}; !reflect.DeepEqual(pageOne.Updated, want) {
		t.Fatalf("page one Updated = %#v", pageOne.Updated)
	}
	if len(pageOne.Destroyed) != 0 {
		t.Fatalf("page one Destroyed = %#v, want empty", pageOne.Destroyed)
	}

	pageTwo, err := engine.Changes(ChangesRequest{
		AccountID:  accountID,
		Type:       dataType,
		SinceState: pageOne.NewState,
		MaxChanges: 2,
	})
	if err != nil {
		t.Fatal(err)
	}
	if pageTwo.HasMoreChanges || pageTwo.NewState != "6" {
		t.Fatalf("page two cursor = %+v", pageTwo)
	}
	if want := []string{"e2", "e3"}; !reflect.DeepEqual(pageTwo.Changed, want) {
		t.Fatalf("page two Changed = %#v", pageTwo.Changed)
	}
	if want := []string{"e2"}; !reflect.DeepEqual(pageTwo.Destroyed, want) {
		t.Fatalf("page two Destroyed = %#v", pageTwo.Destroyed)
	}
	if want := []string{"e3"}; !reflect.DeepEqual(pageTwo.Updated, want) {
		t.Fatalf("page two Updated = %#v", pageTwo.Updated)
	}

	upToDate, err := engine.Changes(ChangesRequest{
		AccountID:  accountID,
		Type:       dataType,
		SinceState: "6",
	})
	if err != nil {
		t.Fatal(err)
	}
	if upToDate.NewState != "6" || len(upToDate.Changed) != 0 || upToDate.HasMoreChanges {
		t.Fatalf("up-to-date response = %+v", upToDate)
	}
}

func TestQueryChangesOutOfOrderInsertionRemovalAndPaging(t *testing.T) {
	engine := NewEngine()
	const accountID = "query-account"
	const dataType = "Email"
	filter := map[string]any{"mailbox": "inbox"}
	sortKeys := []SortKey{{Property: "order", IsAscending: true}}

	initialRecords := []Record{
		{"id": "a", "mailbox": "inbox", "order": 30},
		{"id": "b", "mailbox": "inbox", "order": 10},
		{"id": "c", "mailbox": "inbox", "order": 20},
	}
	for _, record := range initialRecords {
		if _, err := engine.Apply(accountID, dataType, OpCreate, record.ID(), record); err != nil {
			t.Fatal(err)
		}
	}

	initial, err := engine.Query(QueryRequest{
		AccountID: accountID,
		Type:      dataType,
		Filter:    filter,
		Sort:      sortKeys,
	})
	if err != nil {
		t.Fatal(err)
	}
	if want := []string{"b", "c", "a"}; !reflect.DeepEqual(initial.IDs, want) {
		t.Fatalf("initial ordered ids = %#v, want %#v", initial.IDs, want)
	}
	oldQueryState := initial.QueryState

	if _, err := engine.Apply(accountID, dataType, OpCreate, "new-mid", Record{
		"mailbox": "inbox", "order": 15,
	}); err != nil {
		t.Fatal(err)
	}
	if _, err := engine.Apply(accountID, dataType, OpCreate, "new-head", Record{
		"mailbox": "inbox", "order": 5,
	}); err != nil {
		t.Fatal(err)
	}
	if _, err := engine.Apply(accountID, dataType, OpDestroy, "c", nil); err != nil {
		t.Fatal(err)
	}

	changes, err := engine.QueryChanges(QueryChangesRequest{
		AccountID:       accountID,
		Type:            dataType,
		SinceQueryState: oldQueryState,
		Filter:          filter,
		Sort:            sortKeys,
	})
	if err != nil {
		t.Fatal(err)
	}
	if want := []string{"c"}; !reflect.DeepEqual(changes.Removed, want) {
		t.Fatalf("removed = %#v, want %#v", changes.Removed, want)
	}
	wantAdded := []QueryAdded{
		{ID: "new-head", Index: 0},
		{ID: "new-mid", Index: 2},
	}
	if !reflect.DeepEqual(changes.Added, wantAdded) {
		t.Fatalf("added = %#v, want %#v", changes.Added, wantAdded)
	}
	if changes.HasMoreChanges || changes.Total != 4 {
		t.Fatalf("queryChanges metadata = hasMore=%v total=%d", changes.HasMoreChanges, changes.Total)
	}

	patched, err := ApplyQueryChanges(initial.IDs, changes)
	if err != nil {
		t.Fatal(err)
	}
	current, err := engine.Query(QueryRequest{
		AccountID: accountID,
		Type:      dataType,
		Filter:    filter,
		Sort:      sortKeys,
	})
	if err != nil {
		t.Fatal(err)
	}
	if want := []string{"new-head", "b", "new-mid", "a"}; !reflect.DeepEqual(patched, want) {
		t.Fatalf("patched order = %#v, want %#v", patched, want)
	}
	if !reflect.DeepEqual(patched, current.IDs) {
		t.Fatalf("patched %#v does not match current query %#v", patched, current.IDs)
	}

	wire, err := json.Marshal(changes)
	if err != nil {
		t.Fatal(err)
	}
	var wireObject map[string]any
	if err := json.Unmarshal(wire, &wireObject); err != nil {
		t.Fatal(err)
	}
	addedWire := wireObject["added"].([]any)
	firstAdded := addedWire[0].(map[string]any)
	if firstAdded["id"] != "new-head" || firstAdded["index"] != float64(0) {
		t.Fatalf("wire added[0] = %#v", firstAdded)
	}

	pageOne, err := engine.QueryChanges(QueryChangesRequest{
		AccountID:       accountID,
		Type:            dataType,
		SinceQueryState: oldQueryState,
		Filter:          filter,
		Sort:            sortKeys,
		MaxChanges:      1,
	})
	if err != nil {
		t.Fatal(err)
	}
	if !pageOne.HasMoreChanges || !reflect.DeepEqual(pageOne.Removed, []string{"c"}) || len(pageOne.Added) != 0 {
		t.Fatalf("query page one = %+v", pageOne)
	}

	pageTwo, err := engine.QueryChanges(QueryChangesRequest{
		AccountID:       accountID,
		Type:            dataType,
		SinceQueryState: pageOne.NewQueryState,
		Filter:          filter,
		Sort:            sortKeys,
		MaxChanges:      1,
	})
	if err != nil {
		t.Fatal(err)
	}
	if !pageTwo.HasMoreChanges || !reflect.DeepEqual(pageTwo.Added, []QueryAdded{{ID: "new-head", Index: 0}}) {
		t.Fatalf("query page two = %+v", pageTwo)
	}

	pageThree, err := engine.QueryChanges(QueryChangesRequest{
		AccountID:       accountID,
		Type:            dataType,
		SinceQueryState: pageTwo.NewQueryState,
		Filter:          filter,
		Sort:            sortKeys,
		MaxChanges:      1,
	})
	if err != nil {
		t.Fatal(err)
	}
	if pageThree.HasMoreChanges || !reflect.DeepEqual(pageThree.Added, []QueryAdded{{ID: "new-mid", Index: 2}}) {
		t.Fatalf("query page three = %+v", pageThree)
	}

	pagedPatch := cloneStrings(initial.IDs)
	for _, page := range []*QueryChangesResponse{pageOne, pageTwo, pageThree} {
		pagedPatch, err = ApplyQueryChanges(pagedPatch, page)
		if err != nil {
			t.Fatal(err)
		}
	}
	if !reflect.DeepEqual(pagedPatch, current.IDs) {
		t.Fatalf("paged patch result = %#v, want %#v", pagedPatch, current.IDs)
	}

	_, err = engine.QueryChanges(QueryChangesRequest{
		AccountID:       accountID,
		Type:            dataType,
		SinceQueryState: oldQueryState,
		Filter:          map[string]any{"mailbox": "other"},
		Sort:            sortKeys,
	})
	var protocolErr *ProtocolError
	if !errors.As(err, &protocolErr) || protocolErr.Type != ErrorInvalidArguments {
		t.Fatalf("filter mismatch error = %v, want %s", err, ErrorInvalidArguments)
	}

	_, err = engine.QueryChanges(QueryChangesRequest{
		AccountID:       accountID,
		Type:            dataType,
		SinceQueryState: "q-does-not-exist",
		Filter:          filter,
		Sort:            sortKeys,
	})
	if !errors.As(err, &protocolErr) || protocolErr.Type != ErrorCannotCalculateChanges {
		t.Fatalf("missing query cursor error = %v, want %s", err, ErrorCannotCalculateChanges)
	}
}

func TestSyncExecutorSetReferenceChainAndHTTP(t *testing.T) {
	engine := NewEngine()
	executor := NewSyncExecutor(engine)
	executor.Register("Email/ids", func(ctx *CallContext) (any, error) {
		var args struct {
			IDs []string `json:"ids"`
		}
		if err := ctx.DecodeArgs(&args); err != nil {
			return nil, err
		}
		return map[string]any{"ids": args.IDs}, nil
	})

	request := &Request{MethodCalls: []Call{
		{
			Name: "Email/set",
			ID:   "set",
			Arguments: mustJSON(t, map[string]any{
				"accountId": "e2e-account",
				"create": map[string]any{
					"draft-1": map[string]any{"id": "msg-1", "mailbox": "inbox", "order": 10},
					"draft-2": map[string]any{"id": "msg-2", "mailbox": "inbox", "order": 20},
				},
			}),
		},
		{
			Name: "Email/ids",
			ID:   "ref-created",
			Arguments: mustJSON(t, map[string]any{
				"#ids": ResultReference{
					ResultOf: "set",
					Name:     "Email/set",
					Path:     "/created/*/id",
				},
			}),
		},
		{
			Name: "Email/ids",
			ID:   "ref-chain",
			Arguments: mustJSON(t, map[string]any{
				"#ids": ResultReference{
					ResultOf: "ref-created",
					Name:     "Email/ids",
					Path:     "/ids",
				},
			}),
		},
		{
			Name: "Email/query",
			ID:   "query",
			Arguments: mustJSON(t, map[string]any{
				"accountId": "e2e-account",
				"filter":    map[string]any{"mailbox": "inbox"},
				"sort":      []any{map[string]any{"property": "order", "isAscending": true}},
			}),
		},
	}}

	responses := executor.Execute(context.Background(), request)
	if len(responses) != 4 {
		t.Fatalf("responses = %d", len(responses))
	}
	setArgs := responseArguments(t, responses[0])
	created := setArgs["created"].(map[string]any)
	firstCreated := created["draft-1"].(map[string]any)
	if firstCreated["id"] != "msg-1" {
		t.Fatalf("created draft-1 = %#v", firstCreated)
	}

	createdIDsResponse := responseArguments(t, responses[1])
	createdIDs, ok := createdIDsResponse["ids"].([]any)
	if !ok || len(createdIDs) != 2 || createdIDs[0] != "msg-1" || createdIDs[1] != "msg-2" {
		t.Fatalf("created wildcard chain ids = %#v", createdIDsResponse["ids"])
	}
	chainIDsResponse := responseArguments(t, responses[2])
	chainIDs, ok := chainIDsResponse["ids"].([]any)
	if !ok || len(chainIDs) != 2 || chainIDs[0] != "msg-1" || chainIDs[1] != "msg-2" {
		t.Fatalf("second-hop chain ids = %#v", chainIDsResponse["ids"])
	}

	queryArgs := responseArguments(t, responses[3])
	queryIDs := queryArgs["ids"].([]any)
	if len(queryIDs) != 2 || queryIDs[0] != "msg-1" || queryIDs[1] != "msg-2" {
		t.Fatalf("HTTP-adjacent query ids = %#v", queryArgs["ids"])
	}

	recorder := httptest.NewRecorder()
	payload := `{"methodCalls":[["Email/query",{"accountId":"e2e-account","filter":{"mailbox":"inbox"},"sort":[{"property":"order","isAscending":true}]},"http-query"]]}`
	httpRequest := httptest.NewRequest(http.MethodPost, "/jmap", strings.NewReader(payload))
	httpRequest.Header.Set("Content-Type", "application/json")
	executor.ServeHTTP(recorder, httpRequest)
	if recorder.Code != http.StatusOK {
		t.Fatalf("HTTP status = %d, body=%s", recorder.Code, recorder.Body.String())
	}
	var batch BatchResponse
	if err := json.Unmarshal(recorder.Body.Bytes(), &batch); err != nil {
		t.Fatal(err)
	}
	if len(batch.MethodResponses) != 1 || batch.MethodResponses[0].Name != "Email/query" {
		t.Fatalf("HTTP batch responses = %#v", batch.MethodResponses)
	}
	httpQueryArgs := batch.MethodResponses[0].Arguments.(map[string]any)
	if ids := httpQueryArgs["ids"].([]any); len(ids) != 2 || ids[0] != "msg-1" {
		t.Fatalf("HTTP query ids = %#v", httpQueryArgs["ids"])
	}
}

func TestExecutorMapsTruncatedChangeWindowToJMAPError(t *testing.T) {
	engine := NewEngine(WithHistoryDepth(2))
	for index := 1; index <= 4; index++ {
		_, err := engine.Apply("error-account", "Email", OpCreate,
			fmt.Sprintf("m%d", index), Record{"sequence": index})
		if err != nil {
			t.Fatal(err)
		}
	}

	executor := NewSyncExecutor(engine)
	payload := []byte(`{
		"methodCalls": [[
			"Email/changes",
			{"accountId":"error-account","sinceState":"1"},
			"changes-call"
		]]
	}`)
	encoded, err := executor.ExecuteJSON(context.Background(), payload)
	if err != nil {
		t.Fatal(err)
	}
	var batch BatchResponse
	if err := json.Unmarshal(encoded, &batch); err != nil {
		t.Fatal(err)
	}
	if len(batch.MethodResponses) != 1 {
		t.Fatalf("responses = %#v", batch.MethodResponses)
	}
	response := batch.MethodResponses[0]
	if response.Name != "error" || response.CallID != "changes-call" {
		t.Fatalf("response = %#v", response)
	}
	arguments := response.Arguments.(map[string]any)
	if arguments["type"] != ErrorCannotCalculateChanges {
		t.Fatalf("error arguments = %#v", arguments)
	}
}
