package cluster

import "testing"

func TestHashTagExtraction(t *testing.T) {
	cases := []struct {
		key  string
		want string
	}{
		{"plain", "plain"},
		{"{user1000}.following", "user1000"},
		{"{bar}", "bar"},
		{"a{b}c{d}", "b"},            // only the first {...} pair matters
		{"foo{}{bar}", "foo{}{bar}"}, // empty first tag -> whole key
		{"{}", "{}"},                 // empty tag -> whole key
		{"foo{bar", "foo{bar"},       // no closing brace -> whole key
		{"foo}bar{", "foo}bar{"},     // '}' before '{' -> whole key
		{"", ""},
	}
	for _, tc := range cases {
		if got := HashTag(tc.key); got != tc.want {
			t.Errorf("HashTag(%q) = %q, want %q", tc.key, got, tc.want)
		}
	}
}

func TestHashTagSlotEquivalence(t *testing.T) {
	if KeySlot("{user1000}.following") != KeySlot("{user1000}.followers") {
		t.Error("keys sharing a hash tag must map to the same slot")
	}
	if KeySlot("a{b}c{d}") != KeySlot("b") {
		t.Error("a{b}c{d} must hash on tag \"b\" only")
	}
	if KeySlot("{x}1") != KeySlot("{x}2") || KeySlot("{x}1") != KeySlot("x") {
		t.Error("{x}1, {x}2 and x must share a slot")
	}
	if KeySlot("foo{}{bar}") == KeySlot("bar") {
		t.Error("empty first tag must not select a later tag")
	}
	if KeySlot("foo{bar") == KeySlot("bar") {
		t.Error("unclosed tag must not take effect")
	}
}
