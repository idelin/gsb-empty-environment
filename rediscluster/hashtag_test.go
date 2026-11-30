package rediscluster

import "testing"

func TestHashTagExtraction(t *testing.T) {
	cases := []struct {
		name string
		key  string
		tag  string
	}{
		{"no braces", "plainkey", "plainkey"},
		{"empty key", "", ""},
		{"empty braces ignored", "{}", "{}"},
		{"empty braces then key ignored", "{}foo", "{}foo"},
		{"simple tag", "{user}.name", "user"},
		{"tag only", "{user}", "user"},
		{"open without close ignored", "{user", "{user"},
		{"close without open ignored", "user}", "user}"},
		{"empty pair before valid pair ignored", "{}{real}", "{}{real}"},
		{"first open wins", "{a}{b}", "a"},
		{"first close after first open", "{a}b{c}", "a"},
		{"nested-looking braces use first close", "{a{b}c}", "a{b"},
		{"single char tag", "{x}:1", "x"},
		{"braces with spaces count", "{ }:1", " "},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if got := HashTag(tc.key); got != tc.tag {
				t.Fatalf("HashTag(%q) = %q, want %q", tc.key, got, tc.tag)
			}
		})
	}
}

func TestHashTagColocatesSlots(t *testing.T) {
	keys := []string{
		"{user1000}.followers",
		"{user1000}.following",
		"{user1000}.posts",
	}
	base := HashSlot(keys[0])
	for _, key := range keys[1:] {
		if HashSlot(key) != base {
			t.Fatalf("key %q mapped to %d, want colocated slot %d", key, HashSlot(key), base)
		}
	}
}

func TestEmptyBracesDoNotColocate(t *testing.T) {
	// An empty "{}" is not a hash tag, so different suffixes hash separately.
	if HashSlot("{}a") == HashSlot("{}b") {
		t.Fatalf("empty braces incorrectly forced colocation")
	}
}

func TestCheckSameSlotRejectsCrossSlot(t *testing.T) {
	first, second := findCrossSlotKeys()
	if _, err := checkSameSlot([]string{first, second}); err != ErrCrossSlot {
		t.Fatalf("checkSameSlot cross-slot err = %v, want ErrCrossSlot", err)
	}
	if slot, err := checkSameSlot([]string{"{tag}:1", "{tag}:2"}); err != nil {
		t.Fatalf("same-slot check failed: %v", err)
	} else if slot != HashSlot("{tag}:1") {
		t.Fatalf("returned slot %d, want %d", slot, HashSlot("{tag}:1"))
	}
}

func findCrossSlotKeys() (string, string) {
	for i := 0; ; i++ {
		a := keyForIteration(i)
		for j := i + 1; ; j++ {
			b := keyForIteration(j)
			if HashSlot(a) != HashSlot(b) {
				return a, b
			}
		}
	}
}
