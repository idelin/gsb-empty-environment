package fdbresolver

import (
	"bytes"
	"math/rand"
	"testing"
)

var alphabet = [][]byte{
	[]byte("k0"), []byte("k1"), []byte("k2"), []byte("k3"),
	[]byte("k4"), []byte("k5"), []byte("k6"), []byte("k7"),
}

func TestIntervalHistoryAddAndQuery(t *testing.T) {
	h := NewIntervalHistory()
	mustAdd(t, h, "k0", "k2", 1)
	mustAdd(t, h, "k1", "k3", 3)

	cases := []struct {
		begin, end string
		want       uint64
	}{
		{"k0", "k1", 1},
		{"k1", "k2", 3},
		{"k2", "k3", 3},
		{"k3", "k4", 0},
		{"k0", "k3", 3},
		// [k0,k2) spans two cells; the second cell was overwritten at 3.
		{"k0", "k2", 3},
	}
	for _, tc := range cases {
		got, err := h.MaxVersion([]byte(tc.begin), []byte(tc.end))
		if err != nil {
			t.Fatalf("MaxVersion(%s,%s): %v", tc.begin, tc.end, err)
		}
		if got != tc.want {
			t.Fatalf("MaxVersion(%s,%s)=%d want %d", tc.begin, tc.end, got, tc.want)
		}
	}
}

func TestBoundaryAdjacentRangesDoNotConflict(t *testing.T) {
	h := NewIntervalHistory()
	mustAdd(t, h, "a", "b", 5)
	mustAdd(t, h, "b", "c", 6)

	got, _ := h.MaxVersion([]byte("a"), []byte("b"))
	if got != 5 {
		t.Fatalf("[a,b)=%d want 5", got)
	}
	got, _ = h.MaxVersion([]byte("b"), []byte("c"))
	if got != 6 {
		t.Fatalf("[b,c)=%d want 6", got)
	}
	got, _ = h.MaxVersion([]byte("a"), []byte("c"))
	if got != 6 {
		t.Fatalf("[a,c)=%d want 6", got)
	}
}

func mustAdd(t *testing.T, h *IntervalHistory, begin, end string, version uint64) {
	t.Helper()
	if err := h.AddRange([]byte(begin), []byte(end), version); err != nil {
		t.Fatalf("AddRange(%s,%s,%d): %v", begin, end, version, err)
	}
}

func TestArbitraryLengthByteKeys(t *testing.T) {
	h := NewIntervalHistory()
	// Keys with differing lengths, including 0x00 bytes and prefix
	// relationships, must use raw lexicographic byte ordering.
	keys := [][]byte{
		{0x00},
		{0x00, 0x00},
		{0x00, 0x01},
		{0x01},
		{0x01, 0x00, 0xff},
		{0x02},
		{0xff, 0xff},
	}
	brute := make([]uint64, len(keys)-1)
	var version uint64
	rng := rand.New(rand.NewSource(99))
	for op := 0; op < 200; op++ {
		lo := rng.Intn(len(keys) - 1)
		hi := lo + 1 + rng.Intn(len(keys)-1-lo)
		version += 1 + uint64(rng.Intn(3))
		if err := h.AddRange(keys[lo], keys[hi], version); err != nil {
			t.Fatal(err)
		}
		for i := lo; i < hi; i++ {
			if version > brute[i] {
				brute[i] = version
			}
		}
		got, err := h.MaxVersion(keys[lo], keys[hi])
		if err != nil {
			t.Fatal(err)
		}
		var want uint64
		for i := lo; i < hi; i++ {
			if brute[i] > want {
				want = brute[i]
			}
		}
		if got != want {
			t.Fatalf("op %d got %d want %d", op, got, want)
		}
	}
}

func TestPurgeDropsExpiredPartitionsAndMerges(t *testing.T) {
	h := NewIntervalHistory()
	if err := h.AddRange([]byte("k0"), []byte("k4"), 2); err != nil {
		t.Fatal(err)
	}
	if err := h.AddRange([]byte("k1"), []byte("k3"), 10); err != nil {
		t.Fatal(err)
	}

	if !h.Purge(5) {
		t.Fatal("Purge should report a change")
	}
	// After expiration the live partition [k1,k3) keeps v10; all other
	// cells (including the [k3,k4) cell whose v2 was forgotten) read zero.
	cases := []struct {
		begin, end string
		want       uint64
	}{
		{"k0", "k1", 0},
		{"k1", "k2", 10},
		{"k2", "k3", 10},
		{"k3", "k4", 0},
		{"k0", "k4", 10},
	}
	for _, tc := range cases {
		got, _ := h.MaxVersion([]byte(tc.begin), []byte(tc.end))
		if got != tc.want {
			t.Fatalf("post-purge MaxVersion(%s,%s)=%d want %d",
				tc.begin, tc.end, got, tc.want)
		}
	}
	if h.Purge(5) {
		t.Fatal("repeated identical Purge should be a no-op")
	}
}

func TestDefensiveKeyCopy(t *testing.T) {
	h := NewIntervalHistory()
	begin := []byte("a")
	end := []byte("z")
	if err := h.AddRange(begin, end, 7); err != nil {
		t.Fatal(err)
	}
	begin[0] = '0'
	end[0] = '9'
	got, err := h.MaxVersion([]byte("a"), []byte("z"))
	if err != nil {
		t.Fatal(err)
	}
	if got != 7 {
		t.Fatalf("history was corrupted by caller mutation: %d", got)
	}
}

func TestIntervalHistoryValidation(t *testing.T) {
	h := NewIntervalHistory()
	if err := h.AddRange([]byte("b"), []byte("a"), 1); err != ErrInvalidRange {
		t.Fatalf("got %v want ErrInvalidRange", err)
	}
	if err := h.AddRange([]byte("a"), []byte("a"), 1); err != ErrInvalidRange {
		t.Fatalf("got %v want ErrInvalidRange", err)
	}
	if err := h.AddRange(nil, []byte("a"), 1); err != ErrEmptyKey {
		t.Fatalf("got %v want ErrEmptyKey", err)
	}
	if err := h.AddRange([]byte("a"), []byte("b"), 0); err != ErrInvalidVersion {
		t.Fatalf("got %v want ErrInvalidVersion", err)
	}
	if _, err := h.MaxVersion([]byte("b"), []byte("a")); err != ErrInvalidRange {
		t.Fatalf("got %v want ErrInvalidRange", err)
	}
}

// bruteHistory is the reference model: one max version per discrete cell
// between adjacent alphabet keys.
type bruteHistory struct {
	cells []uint64
}

func newBruteHistory() *bruteHistory {
	return &bruteHistory{cells: make([]uint64, len(alphabet)-1)}
}

func (b *bruteHistory) add(lo, hi int, version uint64) {
	for i := lo; i < hi; i++ {
		if version > b.cells[i] {
			b.cells[i] = version
		}
	}
}

func (b *bruteHistory) max(lo, hi int) uint64 {
	var max uint64
	for i := lo; i < hi; i++ {
		if b.cells[i] > max {
			max = b.cells[i]
		}
	}
	return max
}

func (b *bruteHistory) purge(retain uint64) {
	for i := range b.cells {
		if b.cells[i] < retain {
			b.cells[i] = 0
		}
	}
}

func TestHistoryFuzzVsBrute(t *testing.T) {
	rng := rand.New(rand.NewSource(20261130))
	for iter := 0; iter < 200; iter++ {
		h := NewIntervalHistory()
		brute := newBruteHistory()
		var version uint64
		for op := 0; op < 300; op++ {
			lo := rng.Intn(len(alphabet) - 1)
			hi := lo + 1 + rng.Intn(len(alphabet)-1-lo)
			switch rng.Intn(10) {
			case 0, 1, 2, 3, 4:
				version++
				if err := h.AddRange(alphabet[lo], alphabet[hi], version); err != nil {
					t.Fatal(err)
				}
				brute.add(lo, hi, version)
			case 5, 6, 7, 8:
				got, err := h.MaxVersion(alphabet[lo], alphabet[hi])
				if err != nil {
					t.Fatal(err)
				}
				want := brute.max(lo, hi)
				if got != want {
					t.Fatalf("iter %d op %d MaxVersion[%d:%d]=%d want %d",
						iter, op, lo, hi, got, want)
				}
			default:
				retain := uint64(0)
				if version > 2 {
					retain = version - uint64(rng.Intn(3))
				}
				h.Purge(retain)
				brute.purge(retain)
			}
			verifyTreapInvariants(t, h.root)
		}
		// Final full-range comparison.
		got, err := h.MaxVersion(alphabet[0], alphabet[len(alphabet)-1])
		if err != nil {
			t.Fatal(err)
		}
		if want := brute.max(0, len(alphabet)-1); got != want {
			t.Fatalf("final max=%d want %d", got, want)
		}
	}
}

func verifyTreapInvariants(t *testing.T, root *historyNode) {
	t.Helper()
	var walk func(n *historyNode, minKey, maxKey []byte)
	walk = func(n *historyNode, minKey, maxKey []byte) {
		if n == nil {
			return
		}
		if minKey != nil && bytes.Compare(n.key, minKey) <= 0 {
			t.Fatalf("BST order violated at %q", n.key)
		}
		if maxKey != nil && bytes.Compare(n.key, maxKey) >= 0 {
			t.Fatalf("BST order violated at %q", n.key)
		}
		want := n.value
		if n.left != nil && n.left.subMax > want {
			want = n.left.subMax
		}
		if n.right != nil && n.right.subMax > want {
			want = n.right.subMax
		}
		if n.subMax != want {
			t.Fatalf("subMax=%d want %d at %q", n.subMax, want, n.key)
		}
		if n.left != nil && n.left.priority > n.priority {
			t.Fatalf("treap heap invariant violated at %q", n.key)
		}
		if n.right != nil && n.right.priority > n.priority {
			t.Fatalf("treap heap invariant violated at %q", n.key)
		}
		walk(n.left, minKey, n.key)
		walk(n.right, n.key, maxKey)
	}
	walk(root, nil, nil)
}

func TestPurgeAgainstBruteFuzz(t *testing.T) {
	rng := rand.New(rand.NewSource(424242))
	h := NewIntervalHistory()
	brute := newBruteHistory()
	var version uint64
	for op := 0; op < 500; op++ {
		lo := rng.Intn(len(alphabet) - 1)
		hi := lo + 1 + rng.Intn(len(alphabet)-1-lo)
		version++
		if err := h.AddRange(alphabet[lo], alphabet[hi], version); err != nil {
			t.Fatal(err)
		}
		brute.add(lo, hi, version)
		if op%7 == 0 {
			retain := uint64(1)
			if version > 3 {
				retain = version - 2
			}
			h.Purge(retain)
			brute.purge(retain)
		}
	}
	for lo := 0; lo < len(alphabet)-1; lo++ {
		for hi := lo + 1; hi < len(alphabet); hi++ {
			got, err := h.MaxVersion(alphabet[lo], alphabet[hi])
			if err != nil {
				t.Fatal(err)
			}
			if want := brute.max(lo, hi); got != want {
				t.Fatalf("cell range [%d:%d] %d != %d", lo, hi, got, want)
			}
		}
	}
}
