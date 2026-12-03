package jmap

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"reflect"
	"sort"
	"strings"
)

// SortKey is one JMAP sort condition. When decoded from JSON without
// isAscending, JMAP's ascending default is used.
type SortKey struct {
	Property    string `json:"property"`
	IsAscending bool   `json:"isAscending"`
	Collation   string `json:"collation,omitempty"`
}

func (s *SortKey) UnmarshalJSON(data []byte) error {
	var raw map[string]json.RawMessage
	if err := json.Unmarshal(data, &raw); err != nil {
		return err
	}
	if property, ok := raw["property"]; ok {
		if err := json.Unmarshal(property, &s.Property); err != nil {
			return err
		}
	}
	s.IsAscending = true
	if ascending, ok := raw["isAscending"]; ok {
		if err := json.Unmarshal(ascending, &s.IsAscending); err != nil {
			return err
		}
	}
	if collation, ok := raw["collation"]; ok {
		if err := json.Unmarshal(collation, &s.Collation); err != nil {
			return err
		}
	}
	return nil
}

// QueryRequest is the engine-level T/query request. Filter and Sort are kept as
// JSON-compatible values so their canonical wire condition can be fingerprinted.
type QueryRequest struct {
	AccountID      string `json:"accountId"`
	Type           string `json:"-"`
	Filter         any    `json:"filter,omitempty"`
	Sort           any    `json:"sort,omitempty"`
	Position       int    `json:"position,omitempty"`
	Limit          int    `json:"limit,omitempty"`
	CalculateTotal bool   `json:"calculateTotal,omitempty"`
}

// QueryResponse matches the RFC 8620 T/query response arguments.
type QueryResponse struct {
	AccountID  string   `json:"accountId"`
	QueryState string   `json:"queryState"`
	IDs        []string `json:"ids"`
	Total      int      `json:"total"`
	Position   int      `json:"position,omitempty"`
}

// QueryChangesRequest is the engine-level T/queryChanges request.
type QueryChangesRequest struct {
	AccountID       string `json:"accountId"`
	Type            string `json:"-"`
	SinceQueryState string `json:"sinceQueryState"`
	Filter          any    `json:"filter,omitempty"`
	Sort            any    `json:"sort,omitempty"`
	MaxChanges      int    `json:"maxChanges"`
}

// QueryAdded describes one id inserted into the current ordered query result.
// Index is the id's zero-based position in the current full result.
type QueryAdded struct {
	ID    string `json:"id"`
	Index int    `json:"index"`
}

// QueryChangesResponse matches the RFC 8620 T/queryChanges response arguments.
type QueryChangesResponse struct {
	AccountID      string       `json:"accountId"`
	OldQueryState  string       `json:"oldQueryState"`
	NewQueryState  string       `json:"newQueryState"`
	Removed        []string     `json:"removed"`
	Added          []QueryAdded `json:"added"`
	Total          int          `json:"total"`
	HasMoreChanges bool         `json:"hasMoreChanges"`
}

// QuerySnapshot is the retained ordered result represented by a queryState token.
type QuerySnapshot struct {
	State   string
	SpecKey string
	IDs     []string
	Version uint64
}

// Query evaluates filter/sort against the current account records and stores
// the full ordered result under an opaque queryState cursor.
func (e *Engine) Query(request QueryRequest) (*QueryResponse, error) {
	if request.AccountID == "" {
		return nil, NewProtocolError(ErrorInvalidArguments, "accountId is required")
	}
	if request.Type == "" {
		return nil, NewProtocolError(ErrorInvalidArguments, "record type is required")
	}
	if request.Position < 0 || request.Limit < 0 {
		return nil, NewProtocolError(ErrorInvalidArguments, "position and limit must be non-negative")
	}

	e.Store.mu.Lock()
	defer e.Store.mu.Unlock()

	account, exists := e.Store.accounts[request.AccountID]
	if !exists {
		return nil, NewProtocolError(ErrorAccountNotFound, "account %q not found", request.AccountID)
	}

	fullIDs, total, specKey, err := evaluateQueryLocked(account, request.Type, request.Filter, request.Sort)
	if err != nil {
		return nil, err
	}

	pageIDs := cloneStrings(fullIDs)
	if request.Position > 0 || request.Limit > 0 {
		start := request.Position
		if start > total {
			start = total
		}
		end := total
		if request.Limit > 0 && start+request.Limit < end {
			end = start + request.Limit
		}
		pageIDs = cloneStrings(fullIDs[start:end])
	}

	queryState := putQuerySnapshotLocked(account, specKey, account.version, fullIDs, false)
	return &QueryResponse{
		AccountID:  request.AccountID,
		QueryState: queryState,
		IDs:        pageIDs,
		Total:      total,
		Position:   request.Position,
	}, nil
}

// QueryChanges computes the minimal membership patch between the retained
// query cursor and the current ordered result for the same filter/sort.
func (e *Engine) QueryChanges(request QueryChangesRequest) (*QueryChangesResponse, error) {
	if request.AccountID == "" {
		return nil, NewProtocolError(ErrorInvalidArguments, "accountId is required")
	}
	if request.Type == "" {
		return nil, NewProtocolError(ErrorInvalidArguments, "record type is required")
	}
	if request.SinceQueryState == "" {
		return nil, NewProtocolError(ErrorInvalidArguments, "sinceQueryState is required")
	}

	e.Store.mu.Lock()
	defer e.Store.mu.Unlock()

	account, exists := e.Store.accounts[request.AccountID]
	if !exists {
		return nil, NewProtocolError(ErrorAccountNotFound, "account %q not found", request.AccountID)
	}

	oldSnapshot, exists := account.queryCursors[request.SinceQueryState]
	if !exists {
		return nil, NewProtocolError(ErrorCannotCalculateChanges,
			"unknown or expired queryState %q; repeat %s/query and resynchronize the query",
			request.SinceQueryState, request.Type)
	}

	specKey, err := querySpecKey(request.Filter, request.Sort)
	if err != nil {
		return nil, err
	}
	if specKey != oldSnapshot.SpecKey {
		return nil, NewProtocolError(ErrorInvalidArguments,
			"filter and sort must be identical to the conditions used for sinceQueryState")
	}

	currentIDs, total, _, err := evaluateQueryLocked(account, request.Type, request.Filter, request.Sort)
	if err != nil {
		return nil, err
	}

	currentSet := idSet(currentIDs)
	removed := make([]string, 0)
	for _, id := range oldSnapshot.IDs {
		if _, exists := currentSet[id]; !exists {
			removed = append(removed, id)
		}
	}

	oldSet := idSet(oldSnapshot.IDs)
	added := make([]QueryAdded, 0)
	for index, id := range currentIDs {
		if _, exists := oldSet[id]; !exists {
			added = append(added, QueryAdded{ID: id, Index: index})
		}
	}

	if request.MaxChanges <= 0 || len(removed)+len(added) <= request.MaxChanges {
		newState := putQuerySnapshotLocked(account, specKey, account.version, currentIDs, false)
		return &QueryChangesResponse{
			AccountID:      request.AccountID,
			OldQueryState:  request.SinceQueryState,
			NewQueryState:  newState,
			Removed:        removed,
			Added:          added,
			Total:          total,
			HasMoreChanges: false,
		}, nil
	}

	selectedRemoved := removed
	selectedAdded := added
	if len(removed) >= request.MaxChanges {
		selectedRemoved = cloneStrings(removed[:request.MaxChanges])
		selectedAdded = []QueryAdded{}
	} else {
		budget := request.MaxChanges - len(removed)
		selectedRemoved = cloneStrings(removed)
		if len(added) > budget {
			selectedAdded = cloneAdded(added[:budget])
		} else {
			selectedAdded = cloneAdded(added)
		}
	}

	intermediate, err := applyPatchToIDs(oldSnapshot.IDs, selectedRemoved, selectedAdded)
	if err != nil {
		return nil, NewProtocolError(ErrorServerFail, "cannot construct query continuation: %v", err)
	}
	newState := putQuerySnapshotLocked(account, specKey, account.version, intermediate, true)

	return &QueryChangesResponse{
		AccountID:      request.AccountID,
		OldQueryState:  request.SinceQueryState,
		NewQueryState:  newState,
		Removed:        selectedRemoved,
		Added:          selectedAdded,
		Total:          total,
		HasMoreChanges: true,
	}, nil
}

// ApplyQueryChanges applies a QueryChanges patch to a client's ordered id
// array. Additions are processed in ascending index order as required by the
// final-result indices carried by QueryAdded.
func ApplyQueryChanges(current []string, patch *QueryChangesResponse) ([]string, error) {
	if patch == nil {
		return nil, NewProtocolError(ErrorInvalidArguments, "queryChanges patch is required")
	}
	return applyPatchToIDs(current, patch.Removed, patch.Added)
}

func applyPatchToIDs(base []string, removed []string, added []QueryAdded) ([]string, error) {
	result := cloneStrings(base)
	removedSet := idSet(removed)
	filtered := make([]string, 0, len(result))
	for _, id := range result {
		if _, isRemoved := removedSet[id]; !isRemoved {
			filtered = append(filtered, id)
		}
	}

	orderedAdditions := cloneAdded(added)
	sort.SliceStable(orderedAdditions, func(i, j int) bool {
		return orderedAdditions[i].Index < orderedAdditions[j].Index
	})

	for _, addition := range orderedAdditions {
		if addition.Index < 0 || addition.Index > len(filtered) {
			return nil, fmt.Errorf("added id %q has index %d outside current result length %d",
				addition.ID, addition.Index, len(filtered))
		}
		filtered = append(filtered, "")
		copy(filtered[addition.Index+1:], filtered[addition.Index:])
		filtered[addition.Index] = addition.ID
	}
	return filtered, nil
}

func evaluateQueryLocked(account *accountState, dataType string, filter any, sortAny any) ([]string, int, string, error) {
	sortKeys, err := normalizeSortKeys(sortAny)
	if err != nil {
		return nil, 0, "", err
	}
	specKey, err := querySpecKey(filter, sortAny)
	if err != nil {
		return nil, 0, "", err
	}

	records := account.records[dataType]
	ids := make([]string, 0, len(records))
	for id, record := range records {
		if matchesFilter(record, filter) {
			ids = append(ids, id)
		}
	}
	sortQueryIDs(ids, records, sortKeys)
	return ids, len(ids), specKey, nil
}

func normalizeSortKeys(sortAny any) ([]SortKey, error) {
	if sortAny == nil {
		return nil, nil
	}
	raw, err := json.Marshal(sortAny)
	if err != nil {
		return nil, NewProtocolError(ErrorInvalidArguments, "invalid sort condition: %v", err)
	}
	var keys []SortKey
	if err := json.Unmarshal(raw, &keys); err != nil {
		return nil, NewProtocolError(ErrorInvalidArguments, "invalid sort condition: %v", err)
	}
	return keys, nil
}

func querySpecKey(filter any, sortAny any) (string, error) {
	payload := struct {
		Filter any `json:"filter"`
		Sort   any `json:"sort"`
	}{Filter: filter, Sort: sortAny}
	raw, err := json.Marshal(payload)
	if err != nil {
		return "", err
	}
	sum := sha256.Sum256(raw)
	return hex.EncodeToString(sum[:12]), nil
}

func putQuerySnapshotLocked(account *accountState, specKey string, version uint64, ids []string, continuation bool) string {
	if account.queryCursors == nil {
		account.queryCursors = make(map[string]*QuerySnapshot)
	}

	state := fmt.Sprintf("q-%d-%s", version, specKey)
	if continuation {
		account.cursorSeq++
		state = fmt.Sprintf("q-cont-%d-%d-%s", version, account.cursorSeq, specKey)
	}

	snapshot := &QuerySnapshot{
		State:   state,
		SpecKey: specKey,
		IDs:     cloneStrings(ids),
		Version: version,
	}
	account.queryCursors[state] = snapshot
	return state
}

func matchesFilter(record Record, filter any) bool {
	switch condition := filter.(type) {
	case nil:
		return true
	case map[string]any:
		if children, ok := condition["and"]; ok {
			items, ok := children.([]any)
			if !ok {
				return false
			}
			for _, child := range items {
				if !matchesFilter(record, child) {
					return false
				}
			}
		}
		if children, ok := condition["or"]; ok {
			items, ok := children.([]any)
			if !ok || len(items) == 0 {
				return false
			}
			matched := false
			for _, child := range items {
				if matchesFilter(record, child) {
					matched = true
					break
				}
			}
			if !matched {
				return false
			}
		}
		if negation, ok := condition["not"]; ok {
			if matchesFilter(record, negation) {
				return false
			}
		}

		for key, expected := range condition {
			switch key {
			case "and", "or", "not":
				continue
			}
			actual, exists := record[key]
			if !exists || !valuesEqual(actual, expected) {
				return false
			}
		}
		return true
	case []any:
		for _, child := range condition {
			if !matchesFilter(record, child) {
				return false
			}
		}
		return true
	default:
		return false
	}
}

func valuesEqual(actual, expected any) bool {
	if actual == nil || expected == nil {
		return actual == nil && expected == nil
	}
	actualNumber, actualIsNumber := numericFloat(actual)
	expectedNumber, expectedIsNumber := numericFloat(expected)
	if actualIsNumber && expectedIsNumber {
		return actualNumber == expectedNumber
	}
	return reflect.DeepEqual(actual, expected)
}

func numericFloat(value any) (float64, bool) {
	reflected := reflect.ValueOf(value)
	switch reflected.Kind() {
	case reflect.Int, reflect.Int8, reflect.Int16, reflect.Int32, reflect.Int64:
		return float64(reflected.Int()), true
	case reflect.Uint, reflect.Uint8, reflect.Uint16, reflect.Uint32, reflect.Uint64:
		return float64(reflected.Uint()), true
	case reflect.Float32, reflect.Float64:
		return reflected.Float(), true
	default:
		return 0, false
	}
}

func sortQueryIDs(ids []string, records map[string]Record, keys []SortKey) {
	sort.SliceStable(ids, func(i, j int) bool {
		left := records[ids[i]]
		right := records[ids[j]]
		for _, key := range keys {
			comparison := compareValues(left[key.Property], right[key.Property])
			if comparison == 0 {
				continue
			}
			if key.IsAscending {
				return comparison < 0
			}
			return comparison > 0
		}
		return ids[i] < ids[j]
	})
}

func compareValues(left, right any) int {
	if left == nil && right == nil {
		return 0
	}
	if left == nil {
		return 1
	}
	if right == nil {
		return -1
	}

	leftNumber, leftIsNumber := numericFloat(left)
	rightNumber, rightIsNumber := numericFloat(right)
	if leftIsNumber && rightIsNumber {
		switch {
		case leftNumber < rightNumber:
			return -1
		case leftNumber > rightNumber:
			return 1
		default:
			return 0
		}
	}

	leftString, leftIsString := left.(string)
	rightString, rightIsString := right.(string)
	if leftIsString && rightIsString {
		return strings.Compare(leftString, rightString)
	}
	leftBool, leftIsBool := left.(bool)
	rightBool, rightIsBool := right.(bool)
	if leftIsBool && rightIsBool {
		if leftBool == rightBool {
			return 0
		}
		if !leftBool {
			return -1
		}
		return 1
	}
	return strings.Compare(fmt.Sprint(left), fmt.Sprint(right))
}

func idSet(ids []string) map[string]struct{} {
	result := make(map[string]struct{}, len(ids))
	for _, id := range ids {
		result[id] = struct{}{}
	}
	return result
}

func cloneStrings(values []string) []string {
	if values == nil {
		return []string{}
	}
	return append([]string(nil), values...)
}

func cloneAdded(values []QueryAdded) []QueryAdded {
	if values == nil {
		return []QueryAdded{}
	}
	return append([]QueryAdded(nil), values...)
}
