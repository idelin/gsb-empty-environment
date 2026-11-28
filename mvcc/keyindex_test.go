package mvcc

import "testing"

func TestKeyIndexGenerationLifecycle(t *testing.T) {
	ki := &keyIndex{key: []byte("k")}
	ki.put(1, 0)
	ki.put(2, 0)
	if len(ki.generations) != 1 {
		t.Fatalf("expected 1 generation, got %d", len(ki.generations))
	}
	mod, created, ver, err := ki.get(2)
	if err != nil {
		t.Fatalf("get(2): %v", err)
	}
	if mod != (Revision{2, 0}) || created != (Revision{1, 0}) || ver != 2 {
		t.Fatalf("got mod=%v created=%v ver=%d", mod, created, ver)
	}

	if err := ki.tombstone(3, 0); err != nil {
		t.Fatalf("tombstone: %v", err)
	}
	// double delete must fail
	if err := ki.tombstone(4, 0); err != ErrRevisionNotFound {
		t.Fatalf("expected ErrRevisionNotFound, got %v", err)
	}

	// recreate: a brand new generation, version restarts from 1
	ki.put(4, 0)
	if len(ki.generations) != 2 {
		t.Fatalf("expected 2 generations, got %d", len(ki.generations))
	}
	mod, created, ver, err = ki.get(4)
	if err != nil {
		t.Fatalf("get(4): %v", err)
	}
	if mod != (Revision{4, 0}) || created != (Revision{4, 0}) || ver != 1 {
		t.Fatalf("recreated key: got mod=%v created=%v ver=%d, want ver=1", mod, created, ver)
	}

	// history of the first generation is still readable
	_, _, ver, err = ki.get(1)
	if err != nil || ver != 1 {
		t.Fatalf("get(1): ver=%d err=%v", ver, err)
	}
	// the tombstone revision itself is returned; the store flags it
	mod, _, _, err = ki.get(3)
	if err != nil || mod != (Revision{3, 0}) {
		t.Fatalf("get(3): mod=%v err=%v", mod, err)
	}
}

func TestKeyIndexCompactKeepsVersionNumbers(t *testing.T) {
	ki := &keyIndex{key: []byte("k")}
	ki.put(1, 0)
	ki.put(2, 0)
	ki.put(3, 0)

	avail := make(map[Revision]struct{})
	ki.compact(2, avail)
	if _, ok := avail[Revision{1, 0}]; !ok {
		t.Fatalf("rev 1 should be collected, avail=%v", avail)
	}
	if len(avail) != 1 {
		t.Fatalf("only rev 1 may be collected, avail=%v", avail)
	}
	// version numbers survive compaction
	_, _, ver, err := ki.get(2)
	if err != nil || ver != 2 {
		t.Fatalf("get(2) after compact: ver=%d err=%v, want ver=2", ver, err)
	}
	_, _, ver, err = ki.get(3)
	if err != nil || ver != 3 {
		t.Fatalf("get(3) after compact: ver=%d err=%v, want ver=3", ver, err)
	}
}

func TestKeyIndexCompactGenerations(t *testing.T) {
	ki := &keyIndex{key: []byte("k")}
	ki.put(1, 0)
	ki.tombstone(2, 0)
	ki.put(3, 0)
	ki.tombstone(4, 0)
	ki.put(5, 0)
	if len(ki.generations) != 3 {
		t.Fatalf("expected 3 generations, got %d", len(ki.generations))
	}

	avail := make(map[Revision]struct{})
	ki.compact(3, avail)
	// first generation (revs 1,2) fully covered and finished: dropped
	for _, r := range []Revision{{1, 0}, {2, 0}} {
		if _, ok := avail[r]; !ok {
			t.Fatalf("rev %v should be collected", r)
		}
	}
	if len(ki.generations) != 2 {
		t.Fatalf("expected 2 generations left, got %d", len(ki.generations))
	}
	// rev 3 is alive at rev 3 and must survive
	mod, _, ver, err := ki.get(3)
	if err != nil || mod != (Revision{3, 0}) || ver != 1 {
		t.Fatalf("get(3): mod=%v ver=%d err=%v", mod, ver, err)
	}

	avail2 := make(map[Revision]struct{})
	ki.compact(4, avail2)
	// second generation tombstone at 4 is covered: dropped entirely
	for _, r := range []Revision{{3, 0}, {4, 0}} {
		if _, ok := avail2[r]; !ok {
			t.Fatalf("rev %v should be collected", r)
		}
	}
	if len(ki.generations) != 1 {
		t.Fatalf("expected 1 generation left, got %d", len(ki.generations))
	}
	// at rev 4 the key is deleted
	if _, _, _, err := ki.get(4); err != ErrRevisionNotFound {
		t.Fatalf("get(4) should be ErrRevisionNotFound, got %v", err)
	}
	// the live generation is untouched
	mod, _, ver, err = ki.get(5)
	if err != nil || mod != (Revision{5, 0}) || ver != 1 {
		t.Fatalf("get(5): mod=%v ver=%d err=%v", mod, ver, err)
	}
}
