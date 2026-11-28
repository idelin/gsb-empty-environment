package rediscluster

import "testing"

func TestCRC16CCITT(t *testing.T) {
	// Standard XMODEM/CCITT-FALSE check value for "123456789" is 0x31C3.
	if got := CRC16([]byte("123456789")); got != 0x31C3 {
		t.Fatalf("CRC16(\"123456789\") = %#04x, want 0x31c3", got)
	}
	if got := CRC16(nil); got != 0 {
		t.Fatalf("CRC16(nil) = %#04x, want 0", got)
	}
	// CRC-16/CCITT is deterministic and order sensitive.
	if CRC16([]byte("ab")) == CRC16([]byte("ba")) {
		t.Fatal("CRC16 must distinguish input order")
	}
}

func TestKnownRedisSlots(t *testing.T) {
	cases := map[string]int{
		"foo":   12182,
		"bar":   5061,
		"hello": 866,
	}
	for key, want := range cases {
		if got := Slot(key); got != want {
			t.Errorf("Slot(%q) = %d, want %d", key, got, want)
		}
	}
}

func TestHashTag(t *testing.T) {
	cases := []struct {
		key string
		tag string
	}{
		{key: "plain", tag: "plain"},
		{key: "{user100}.profile", tag: "user100"},
		{key: "foo{}{bar}", tag: "foo{}{bar}"}, // first braces are empty
		{key: "foo{{bar}}.baz", tag: "{bar"},   // only first { and first }
		{key: "{only-tag}", tag: "only-tag"},
		{key: "no-closing{brace", tag: "no-closing{brace"}, // no closing brace
		{key: "trailing-open{", tag: "trailing-open{"},
		{key: "{}", tag: "{}"}, // empty braces -> whole key
		{key: "a{}b", tag: "a{}b"},
		{key: "x{tag}y{ignored}", tag: "tag"}, // second pair ignored
	}
	for _, tc := range cases {
		if got := HashTag(tc.key); got != tc.tag {
			t.Errorf("HashTag(%q) = %q, want %q", tc.key, got, tc.tag)
		}
	}
}

func TestSlotRangeAndTagCollocation(t *testing.T) {
	for _, key := range []string{"", "k", "{a}", "{a}:1", "{a}:2", "{}x", "foo{{bar}}"} {
		slot := Slot(key)
		if slot < 0 || slot >= HashSlots {
			t.Fatalf("Slot(%q) = %d out of range [0,%d)", key, slot, HashSlots)
		}
	}

	// Keys sharing a non-empty tag must collide on the same slot.
	group := []string{"{order42}:a", "{order42}:b", "x{order42}y", "{order42}"}
	want := Slot(group[0])
	for _, key := range group[1:] {
		if Slot(key) != want {
			t.Errorf("Slot(%q) = %d, want %d (hash tag collocation)", key, Slot(key), want)
		}
	}

	// Empty braces must not collocate: the whole key is hashed.
	if Slot("{}a") == Slot("{}b") {
		t.Fatal("empty {} must not force keys onto the same slot")
	}
}
