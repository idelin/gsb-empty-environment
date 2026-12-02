package mvto

import "testing"

func TestRootFacade(t *testing.T) {
	db := New()
	tx := db.Begin()
	if err := tx.Write("x", 1); err != nil {
		t.Fatalf("write: %v", err)
	}
	if err := tx.Commit(); err != nil {
		t.Fatalf("commit: %v", err)
	}
	reader := db.BeginReadOnly()
	value, err := reader.Read("x")
	if err != nil {
		t.Fatalf("read: %v", err)
	}
	if value != 1 {
		t.Fatalf("read = %v, want 1", value)
	}
	if err := reader.Commit(); err != nil {
		t.Fatalf("reader commit: %v", err)
	}
}
