package txengine_test

import (
	"testing"
	"time"

	"prescreen.local/ps-771eb63f1d"
)

// This test intentionally uses only the exported package API, proving that the
// engine can be imported as a normal Go package.
func TestImportableAPI(t *testing.T) {
	engine := txengine.NewMemoryEngine(4, txengine.WithTTL(time.Minute))
	txn, err := engine.Begin()
	if err != nil {
		t.Fatal(err)
	}
	if err := txn.Set("a", []byte("A")); err != nil {
		t.Fatal(err)
	}
	if err := txn.Set("b", []byte("B")); err != nil {
		t.Fatal(err)
	}
	if err := txn.Prewrite("a"); err != nil {
		t.Fatal(err)
	}
	if err := txn.Commit(); err != nil {
		t.Fatal(err)
	}

	value, ok, err := engine.Get("b")
	if err != nil || !ok || string(value) != "B" {
		t.Fatalf("Get(b) = %q, %v, %v", value, ok, err)
	}
}
