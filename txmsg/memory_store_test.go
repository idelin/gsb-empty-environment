package txmsg

import (
	"errors"
	"testing"
)

func newTestStore(t *testing.T, topics map[string]int) *MemoryStore {
	t.Helper()
	store := NewMemoryStore()
	for topic, parts := range topics {
		if err := store.EnsureTopic(topic, parts); err != nil {
			t.Fatalf("ensure topic %s: %v", topic, err)
		}
	}
	return store
}

func TestMemoryStoreAppendRead(t *testing.T) {
	store := newTestStore(t, map[string]int{"orders": 1})

	base, err := store.Append("orders", 0, []Record{
		{Value: []byte("a")},
		{Value: []byte("b")},
	})
	if err != nil || base != 0 {
		t.Fatalf("first append base=%d err=%v", base, err)
	}
	base, err = store.Append("orders", 0, []Record{{Value: []byte("c")}})
	if err != nil || base != 2 {
		t.Fatalf("second append base=%d err=%v", base, err)
	}

	batch, err := store.Read("orders", 0, 1, 10)
	if err != nil {
		t.Fatal(err)
	}
	if len(batch.Records) != 2 || string(batch.Records[0].Value) != "b" ||
		string(batch.Records[1].Value) != "c" {
		t.Fatalf("unexpected batch: %+v", batch)
	}
	if batch.BaseOffset != 1 || batch.NextOffset != 3 {
		t.Fatalf("unexpected offsets: base=%d next=%d", batch.BaseOffset, batch.NextOffset)
	}

	tail, err := store.Read("orders", 0, 99, 10)
	if err != nil {
		t.Fatal(err)
	}
	if len(tail.Records) != 0 || tail.NextOffset != 99 {
		t.Fatalf("tail read should be empty: %+v", tail)
	}
}

func TestMemoryStoreAppendMultiAtomic(t *testing.T) {
	store := newTestStore(t, map[string]int{"a": 2, "b": 1})
	err := store.AppendMulti([]AppendEntry{
		{Topic: "a", Partition: 0, Records: []Record{{Value: []byte("x")}}},
		{Topic: "a", Partition: 1, Records: []Record{{Value: []byte("y")}}},
		{Topic: "b", Partition: 0, Records: []Record{{Value: []byte("z")}}},
	})
	if err != nil {
		t.Fatal(err)
	}

	got, err := store.Read("a", 1, 0, 10)
	if err != nil || len(got.Records) != 1 || string(got.Records[0].Value) != "y" {
		t.Fatalf("multi append missing partition record: %+v err=%v", got, err)
	}

	err = store.AppendMulti([]AppendEntry{
		{Topic: "a", Partition: 0, Records: []Record{{Value: []byte("ok")}}},
		{Topic: "missing", Partition: 0, Records: []Record{{Value: []byte("no")}}},
	})
	if err == nil {
		t.Fatal("expected error for unknown topic")
	}
	offsets, _ := store.TopicOffsets("a", 2)
	if offsets[0] != 1 {
		t.Fatalf("failed multi-append must be atomic, offsets=%v", offsets)
	}
}

func TestMemoryStoreRejectsUnknownTopic(t *testing.T) {
	store := NewMemoryStore()
	if _, err := store.Append("nope", 0, []Record{{}}); err == nil {
		t.Fatal("expected unknown topic error")
	}
	if _, err := store.Read("nope", 0, 0, 1); err == nil {
		t.Fatal("expected unknown topic error")
	}
	if err := store.EnsureTopic("x", 0); !errors.Is(err, ErrInvalidConfig) {
		t.Fatalf("expected ErrInvalidConfig, got %v", err)
	}
}
