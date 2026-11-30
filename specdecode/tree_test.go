package specdecode

import (
	"reflect"
	"testing"
)

func TestDraftTreeValidationFlattenMaskAndPositions(t *testing.T) {
	// Intentionally non-preorder input to prove canonical flattening is needed:
	// original indices: 0:root, 1:childA, 2:childB, 3:grandA2, 4:grandA1,
	// 5:grandB1.
	tokens := []int{10, 11, 12, 14, 13, 15}
	parents := []int{-1, 0, 0, 1, 1, 2}

	tree, err := NewDraftTree(tokens, parents)
	if err != nil {
		t.Fatalf("NewDraftTree returned error: %v", err)
	}

	// Iterative preorder pushes children in original order and pops the last,
	// so node 3 is visited before node 4.
	wantOrder := []int{0, 1, 3, 4, 2, 5}
	if got := tree.FlatOrder(); !reflect.DeepEqual(got, wantOrder) {
		t.Fatalf("FlatOrder = %v, want %v", got, wantOrder)
	}
	if tree.Len() != 6 {
		t.Fatalf("Len = %d, want 6", tree.Len())
	}

	wantTokens := []int{10, 11, 14, 13, 12, 15}
	if got := tree.Tokens(); !reflect.DeepEqual(got, wantTokens) {
		t.Fatalf("flattened Tokens = %v, want %v", got, wantTokens)
	}

	// Round-trip mapping between original and canonical indices.
	for ci, oi := range wantOrder {
		if tree.CanonicalIndex(oi) != ci {
			t.Fatalf("CanonicalIndex(%d) = %d, want %d", oi, tree.CanonicalIndex(oi), ci)
		}
		if tree.OriginalIndex(ci) != oi {
			t.Fatalf("OriginalIndex(%d) = %d, want %d", ci, tree.OriginalIndex(ci), oi)
		}
	}

	wantDepth := []int{0, 1, 2, 2, 1, 2}
	for j, want := range wantDepth {
		if got := tree.Depth(j); got != want {
			t.Fatalf("Depth(%d) = %d, want %d", j, got, want)
		}
	}
	if tree.MaxDepth() != 2 {
		t.Fatalf("MaxDepth = %d, want 2", tree.MaxDepth())
	}

	const prefixLen = 7
	wantPositions := []int{7, 8, 9, 9, 8, 9}
	if got := tree.PositionIDs(prefixLen); !reflect.DeepEqual(got, wantPositions) {
		t.Fatalf("PositionIDs = %v, want %v (depth-based, never flat indices)", got, wantPositions)
	}

	mask := tree.CausalMask()
	if len(mask) != 6 || len(mask[0]) != 6 {
		t.Fatalf("mask shape = %dx%d, want 6x6", len(mask), len(mask[0]))
	}

	wantAttend := map[int][]int{
		0: {0},
		1: {0, 1},
		2: {0, 1, 2}, // flat 2 = original node 3 (child of original 1)
		3: {0, 1, 3}, // flat 3 = original node 4 (child of original 1)
		4: {0, 4},
		5: {0, 4, 5},
	}
	for j := 0; j < 6; j++ {
		var got []int
		for i := 0; i < 6; i++ {
			if mask[j][i] {
				got = append(got, i)
			}
		}
		if !reflect.DeepEqual(got, wantAttend[j]) {
			t.Fatalf("row %d attends to %v, want %v", j, got, wantAttend[j])
		}
		// A node must never attend to siblings or descendants.
		for i := 0; i < 6; i++ {
			want := tree.IsAncestor(i, j)
			if mask[j][i] != want {
				t.Fatalf("mask[%d][%d] = %v, want %v", j, i, mask[j][i], want)
			}
		}
	}

	// Ancestor paths and children.
	if got := tree.Ancestors(2); !reflect.DeepEqual(got, []int{0, 1, 2}) {
		t.Fatalf("Ancestors(2) = %v, want [0 1 2]", got)
	}
	if got := tree.Children(1); !reflect.DeepEqual(got, []int{2, 3}) {
		t.Fatalf("Children(1) = %v, want [2 3]", got)
	}
	if tree.IsAncestor(1, 3) != true || tree.IsAncestor(3, 1) != false || tree.IsAncestor(4, 2) != false {
		t.Fatal("IsAncestor topology relations incorrect")
	}

	// Returned slices must be independent copies.
	mask[0][0] = false
	if !tree.CausalMask()[0][0] {
		t.Fatal("CausalMask returned shared storage")
	}
}

func TestDraftTreeInvalidTopologies(t *testing.T) {
	cases := []struct {
		name    string
		tokens  []int
		parents []int
	}{
		{"empty", nil, nil},
		{"length mismatch", []int{1, 2}, []int{-1}},
		{"no root", []int{1, 2}, []int{1, 0}},
		{"two roots", []int{1, 2}, []int{-1, -1}},
		{"self parent", []int{1, 2}, []int{1, 1}},
		{"parent out of range", []int{1, 2}, []int{-1, 9}},
		{"disconnected", []int{1, 2, 3}, []int{-1, -1, 1}},
		{"cycle", []int{1, 2, 3}, []int{-1, 2, 1}},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if _, err := NewDraftTree(tc.tokens, tc.parents); err == nil {
				t.Fatalf("NewDraftTree(%s) expected error, got nil", tc.name)
			}
		})
	}
}

func TestPositionIDsPanicOnNegativePrefix(t *testing.T) {
	tree, err := NewDraftTree([]int{1, 2}, []int{-1, 0})
	if err != nil {
		t.Fatalf("NewDraftTree: %v", err)
	}
	defer func() {
		if recover() == nil {
			t.Fatal("PositionIDs with negative prefix should panic")
		}
	}()
	_ = tree.PositionIDs(-1)
}
