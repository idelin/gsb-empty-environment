package cascades_test

import (
	"testing"

	cascades "prescreen.local/ps-a874b27980"
)

func TestExternalImport(t *testing.T) {
	cat := cascades.NewCatalog(
		cascades.NewTable("T", 100, map[string]cascades.ColumnStats{
			"id": {Distinct: 100},
		}),
	)
	plan, err := cascades.Optimize(cascades.Scan("T"), cat, cascades.NoProps(), cascades.NoCostBound)
	if err != nil {
		t.Fatal(err)
	}
	if plan.Op != cascades.SeqScan {
		t.Fatalf("unexpected operator %s", plan.Op)
	}
}
