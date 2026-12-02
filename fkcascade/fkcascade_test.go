package fkcascade_test

import (
	"errors"
	"reflect"
	"testing"

	fk "prescreen.local/ps-69bcd10db0/fkcascade"
)

func compileSchema(t *testing.T, tables []*fk.Table, fks []*fk.ForeignKey) *fk.Schema {
	t.Helper()
	schema, err := fk.CompileSchema(tables, fks)
	if err != nil {
		t.Fatalf("CompileSchema returned error: %v", err)
	}
	return schema
}

func newDB(t *testing.T, schema *fk.Schema) *fk.DB {
	t.Helper()
	db, err := fk.NewDB(schema)
	if err != nil {
		t.Fatalf("NewDB returned error: %v", err)
	}
	return db
}

func mustInsert(t *testing.T, db *fk.DB, table string, values map[string]any) fk.RowID {
	t.Helper()
	id, err := db.Insert(table, values)
	if err != nil {
		t.Fatalf("db.Insert(%s, %v) unexpected error: %v", table, values, err)
	}
	return id
}

func rowByColumn(t *testing.T, db *fk.DB, table, column string, want any) *fk.Row {
	t.Helper()
	for _, r := range db.Rows(table) {
		if reflect.DeepEqual(r.Values[column], want) {
			return r
		}
	}
	t.Fatalf("no row in %s with %s=%v", table, column, want)
	return nil
}

func assertCount(t *testing.T, db *fk.DB, table string, want int) {
	t.Helper()
	if got := db.Count(table); got != want {
		t.Fatalf("count(%s) = %d, want %d; rows=%v", table, got, want, db.Rows(table))
	}
}

func assertRowValue(t *testing.T, db *fk.DB, table string, id fk.RowID, column string, want any) {
	t.Helper()
	row, ok := db.Row(table, id)
	if !ok {
		t.Fatalf("row %s#%d not found", table, id)
	}
	if got := row.Values[column]; !reflect.DeepEqual(got, want) {
		t.Fatalf("row %s#%d.%s = %#v, want %#v", table, id, column, got, want)
	}
}

// TestSelfReferentialTreeCascade verifies multi-level CASCADE closure on a
// self-referencing tree, including deep traversal and leaf deletion.
func TestSelfReferentialTreeCascade(t *testing.T) {
	schema := compileSchema(t,
		[]*fk.Table{{Name: "node", Columns: []string{"id", "parent_id", "label"}, PrimaryKey: []string{"id"}}},
		[]*fk.ForeignKey{{
			Name: "node_parent", Table: "node", Columns: []string{"parent_id"},
			RefTable: "node", RefColumns: []string{"id"}, OnDelete: fk.ActionCascade,
		}},
	)

	t.Run("delete root cascades whole tree", func(t *testing.T) {
		db := newDB(t, schema)
		root := mustInsert(t, db, "node", map[string]any{"id": 1, "parent_id": nil, "label": "root"})
		mustInsert(t, db, "node", map[string]any{"id": 2, "parent_id": 1, "label": "a"})
		mustInsert(t, db, "node", map[string]any{"id": 3, "parent_id": 1, "label": "b"})
		mustInsert(t, db, "node", map[string]any{"id": 4, "parent_id": 2, "label": "a1"})
		mustInsert(t, db, "node", map[string]any{"id": 5, "parent_id": 2, "label": "a2"})
		mustInsert(t, db, "node", map[string]any{"id": 6, "parent_id": 3, "label": "b1"})
		assertCount(t, db, "node", 6)

		if err := db.Delete("node", root); err != nil {
			t.Fatalf("Delete root: %v", err)
		}
		assertCount(t, db, "node", 0)
	})

	t.Run("delete leaf removes only leaf", func(t *testing.T) {
		db := newDB(t, schema)
		mustInsert(t, db, "node", map[string]any{"id": 1, "parent_id": nil})
		mustInsert(t, db, "node", map[string]any{"id": 2, "parent_id": 1})
		leaf := mustInsert(t, db, "node", map[string]any{"id": 4, "parent_id": 2})
		mustInsert(t, db, "node", map[string]any{"id": 5, "parent_id": 2})

		if err := db.Delete("node", leaf); err != nil {
			t.Fatalf("Delete leaf: %v", err)
		}
		assertCount(t, db, "node", 3)
		if _, ok := db.Row("node", leaf); ok {
			t.Fatalf("leaf row %d still present", leaf)
		}
		// Remaining tree still satisfies the self reference.
		if err := db.CheckIntegrity(); err != nil {
			t.Fatalf("integrity after leaf delete: %v", err)
		}
	})

	t.Run("deep chain traversal terminates", func(t *testing.T) {
		db := newDB(t, schema)
		const depth = 1000
		st := db.NewStatement()
		for i := 1; i <= depth; i++ {
			values := map[string]any{"id": i}
			if i > 1 {
				values["parent_id"] = i - 1
			} else {
				values["parent_id"] = nil
			}
			st.Insert("node", values)
		}
		if _, err := st.Execute(); err != nil {
			t.Fatalf("bulk chain insert: %v", err)
		}
		assertCount(t, db, "node", depth)

		root := rowByColumn(t, db, "node", "id", 1).ID
		if err := db.Delete("node", root); err != nil {
			t.Fatalf("Delete deep chain root: %v", err)
		}
		assertCount(t, db, "node", 0)
	})
}

// TestRingForeignKeyCycle verifies termination and complete closure for a
// cyclic two-table reference graph populated with cyclic row data (loaded in a
// single atomic statement so the end-of-statement check accepts the cycle).
func TestRingForeignKeyCycle(t *testing.T) {
	schema := compileSchema(t,
		[]*fk.Table{
			{Name: "a", Columns: []string{"id", "b_id"}, PrimaryKey: []string{"id"}},
			{Name: "b", Columns: []string{"id", "a_id"}, PrimaryKey: []string{"id"}},
		},
		[]*fk.ForeignKey{
			{Name: "a_to_b", Table: "a", Columns: []string{"b_id"}, RefTable: "b", RefColumns: []string{"id"}, OnDelete: fk.ActionCascade},
			{Name: "b_to_a", Table: "b", Columns: []string{"a_id"}, RefTable: "a", RefColumns: []string{"id"}, OnDelete: fk.ActionCascade},
		},
	)
	db := newDB(t, schema)

	st := db.NewStatement()
	// Interlocking cycles and branches, every row reachable from a100.
	st.Insert("a", map[string]any{"id": 100, "b_id": 200})
	st.Insert("b", map[string]any{"id": 200, "a_id": 100})
	st.Insert("a", map[string]any{"id": 101, "b_id": 201})
	st.Insert("b", map[string]any{"id": 201, "a_id": 100})
	st.Insert("b", map[string]any{"id": 202, "a_id": 100})
	st.Insert("a", map[string]any{"id": 102, "b_id": 202})
	st.Insert("b", map[string]any{"id": 203, "a_id": 102})
	st.Insert("a", map[string]any{"id": 103, "b_id": 203})
	if _, err := st.Execute(); err != nil {
		t.Fatalf("cyclic fixture insert: %v", err)
	}
	assertCount(t, db, "a", 4)
	assertCount(t, db, "b", 4)

	root := rowByColumn(t, db, "a", "id", 100).ID
	if err := db.Delete("a", root); err != nil {
		t.Fatalf("Delete cyclic root: %v", err)
	}
	assertCount(t, db, "a", 0)
	assertCount(t, db, "b", 0)
}

// TestCompositeKeyMatchNullBoundary exercises MATCH SIMPLE vs MATCH FULL for
// composite foreign keys containing NULL components, both for row checks and
// for cascade targeting.
func TestCompositeKeyMatchNullBoundary(t *testing.T) {
	buildSchema := func(match fk.MatchMode, onDelete fk.Action) *fk.Schema {
		return compileSchema(t,
			[]*fk.Table{
				{Name: "dept", Columns: []string{"tenant", "code", "name"}, PrimaryKey: []string{"tenant", "code"}},
				{Name: "emp", Columns: []string{"id", "tenant", "dept_code"}, PrimaryKey: []string{"id"}},
			},
			[]*fk.ForeignKey{{
				Name: "emp_dept", Table: "emp", Columns: []string{"tenant", "dept_code"},
				RefTable: "dept", RefColumns: []string{"tenant", "code"},
				OnDelete: onDelete, OnUpdate: fk.ActionCascade, Match: match,
			}},
		)
	}

	t.Run("MATCH SIMPLE allows partial and all NULL keys", func(t *testing.T) {
		db := newDB(t, buildSchema(fk.MatchSimple, fk.ActionCascade))
		mustInsert(t, db, "dept", map[string]any{"tenant": "t1", "code": 10, "name": "eng"})

		mustInsert(t, db, "emp", map[string]any{"id": 1, "tenant": "t1", "dept_code": 10})
		mustInsert(t, db, "emp", map[string]any{"id": 2, "tenant": "t1", "dept_code": nil})
		mustInsert(t, db, "emp", map[string]any{"id": 3, "tenant": nil, "dept_code": 10})
		mustInsert(t, db, "emp", map[string]any{"id": 4, "tenant": nil, "dept_code": nil})
		assertCount(t, db, "emp", 4)

		_, err := db.Insert("emp", map[string]any{"id": 5, "tenant": "t1", "dept_code": 999})
		if !errors.Is(err, fk.ErrFKViolation) {
			t.Fatalf("orphan composite key error = %v, want errors.Is ErrFKViolation", err)
		}
		assertCount(t, db, "emp", 4) // failed insert rolled back
	})

	t.Run("MATCH FULL rejects partial NULL but accepts all NULL", func(t *testing.T) {
		db := newDB(t, buildSchema(fk.MatchFull, fk.ActionCascade))
		mustInsert(t, db, "dept", map[string]any{"tenant": "t1", "code": 10})

		mustInsert(t, db, "emp", map[string]any{"id": 1, "tenant": "t1", "dept_code": 10})
		mustInsert(t, db, "emp", map[string]any{"id": 2, "tenant": nil, "dept_code": nil})

		for _, vals := range []map[string]any{
			{"id": 3, "tenant": "t1", "dept_code": nil},
			{"id": 4, "tenant": nil, "dept_code": 10},
		} {
			_, err := db.Insert("emp", vals)
			if !errors.Is(err, fk.ErrMatchFull) {
				t.Fatalf("partial NULL under MATCH FULL (%v): err=%v, want ErrMatchFull", vals, err)
			}
			var matchErr *fk.MatchFullError
			if !errors.As(err, &matchErr) {
				t.Fatalf("error %v is not *fk.MatchFullError", err)
			}
		}
		_, err := db.Insert("emp", map[string]any{"id": 5, "tenant": "t1", "dept_code": 999})
		if !errors.Is(err, fk.ErrFKViolation) || errors.Is(err, fk.ErrMatchFull) {
			t.Fatalf("full non-null orphan should be plain FK violation, got %v", err)
		}
		assertCount(t, db, "emp", 2)
	})

	t.Run("SIMPLE cascade does not touch partial-NULL child rows", func(t *testing.T) {
		db := newDB(t, buildSchema(fk.MatchSimple, fk.ActionCascade))
		dept := mustInsert(t, db, "dept", map[string]any{"tenant": "t1", "code": 10})
		full1 := mustInsert(t, db, "emp", map[string]any{"id": 1, "tenant": "t1", "dept_code": 10})
		full2 := mustInsert(t, db, "emp", map[string]any{"id": 2, "tenant": "t1", "dept_code": 10})
		partial := mustInsert(t, db, "emp", map[string]any{"id": 3, "tenant": "t1", "dept_code": nil})

		if err := db.Delete("dept", dept); err != nil {
			t.Fatalf("delete dept: %v", err)
		}
		assertCount(t, db, "emp", 1)
		if _, ok := db.Row("emp", full1); ok {
			t.Fatal("fully matching emp row should have been cascade deleted")
		}
		if _, ok := db.Row("emp", full2); ok {
			t.Fatal("second fully matching emp row should have been cascade deleted")
		}
		if _, ok := db.Row("emp", partial); !ok {
			t.Fatal("partial-NULL emp row is not a reference and must survive")
		}
	})

	t.Run("SET NULL cascade produces MATCH FULL legal all-NULL key", func(t *testing.T) {
		db := newDB(t, buildSchema(fk.MatchFull, fk.ActionSetNull))
		dept := mustInsert(t, db, "dept", map[string]any{"tenant": "t1", "code": 10})
		emp := mustInsert(t, db, "emp", map[string]any{"id": 1, "tenant": "t1", "dept_code": 10})

		if err := db.Delete("dept", dept); err != nil {
			t.Fatalf("SET NULL cascade under MATCH FULL: %v", err)
		}
		assertRowValue(t, db, "emp", emp, "tenant", nil)
		assertRowValue(t, db, "emp", emp, "dept_code", nil)
	})
}

// diamondSchema builds the converging diamond: root -> left/right branches ->
// bottom, where the two bottom edges carry configurable delete actions.
func diamondSchema(leftBottomAction, rightBottomAction fk.Action) *fk.Schema {
	schema, err := fk.CompileSchema(
		[]*fk.Table{
			{Name: "root", Columns: []string{"id"}, PrimaryKey: []string{"id"}},
			{Name: "branch_l", Columns: []string{"id", "root_id"}, PrimaryKey: []string{"id"}},
			{Name: "branch_r", Columns: []string{"id", "root_id"}, PrimaryKey: []string{"id"}},
			{Name: "bottom", Columns: []string{"id", "left_id", "right_id"}, PrimaryKey: []string{"id"}},
		},
		[]*fk.ForeignKey{
			{Name: "root_to_l", Table: "branch_l", Columns: []string{"root_id"}, RefTable: "root", RefColumns: []string{"id"}, OnDelete: fk.ActionCascade},
			{Name: "root_to_r", Table: "branch_r", Columns: []string{"root_id"}, RefTable: "root", RefColumns: []string{"id"}, OnDelete: fk.ActionCascade},
			{Name: "l_to_bottom", Table: "bottom", Columns: []string{"left_id"}, RefTable: "branch_l", RefColumns: []string{"id"}, OnDelete: leftBottomAction},
			{Name: "r_to_bottom", Table: "bottom", Columns: []string{"right_id"}, RefTable: "branch_r", RefColumns: []string{"id"}, OnDelete: rightBottomAction},
		},
	)
	if err != nil {
		panic(err)
	}
	return schema
}

func seedDiamond(t *testing.T, db *fk.DB) (root, left, right, bottom fk.RowID) {
	t.Helper()
	root = mustInsert(t, db, "root", map[string]any{"id": 1})
	left = mustInsert(t, db, "branch_l", map[string]any{"id": 10, "root_id": 1})
	right = mustInsert(t, db, "branch_r", map[string]any{"id": 20, "root_id": 1})
	bottom = mustInsert(t, db, "bottom", map[string]any{"id": 100, "left_id": 10, "right_id": 20})
	return
}

// TestDiamondConflictAbortsAndRollsBack is the headline multi-path conflict
// test: one bottom row is demanded DELETE via the left path and SET NULL via
// the right path. The statement must fail with ErrConflict and roll back.
func TestDiamondConflictAbortsAndRollsBack(t *testing.T) {
	db := newDB(t, diamondSchema(fk.ActionCascade, fk.ActionSetNull))
	root, left, right, bottom := seedDiamond(t, db)

	_, err := db.NewStatement().Delete("root", root).Execute()
	if !errors.Is(err, fk.ErrConflict) {
		t.Fatalf("diamond delete error = %v, want errors.Is ErrConflict", err)
	}
	var conflict *fk.ConflictError
	if !errors.As(err, &conflict) {
		t.Fatalf("error %v is not *fk.ConflictError", err)
	}
	if conflict.Table != "bottom" || conflict.RowID != bottom {
		t.Fatalf("conflict target = %s#%d, want bottom#%d", conflict.Table, conflict.RowID, bottom)
	}
	if len(conflict.Existing) == 0 || conflict.Incoming == "" {
		t.Fatalf("conflict should carry both provenance traces: %+v", conflict)
	}
	t.Logf("diamond conflict report:\n%v", err)

	// Atomic rollback: every row and every value is exactly as seeded.
	assertCount(t, db, "root", 1)
	assertCount(t, db, "branch_l", 1)
	assertCount(t, db, "branch_r", 1)
	assertCount(t, db, "bottom", 1)
	assertRowValue(t, db, "bottom", bottom, "left_id", 10)
	assertRowValue(t, db, "bottom", bottom, "right_id", 20)
	assertRowValue(t, db, "branch_l", left, "root_id", 1)
	assertRowValue(t, db, "branch_r", right, "root_id", 1)
}

// TestDiamondCompatibleConvergence shows that converging demands merge when
// they are compatible: duplicate DELETEs collapse, and SET NULL on distinct
// columns merges into one update.
func TestDiamondCompatibleConvergence(t *testing.T) {
	t.Run("duplicate cascade deletes merge", func(t *testing.T) {
		db := newDB(t, diamondSchema(fk.ActionCascade, fk.ActionCascade))
		root, _, _, _ := seedDiamond(t, db)
		result, err := db.NewStatement().Delete("root", root).Execute()
		if err != nil {
			t.Fatalf("all-CASCADE diamond should converge without conflict: %v", err)
		}
		assertCount(t, db, "root", 0)
		assertCount(t, db, "branch_l", 0)
		assertCount(t, db, "branch_r", 0)
		assertCount(t, db, "bottom", 0)
		// The bottom row appears once in the applied plan despite two paths.
		bottomDeletes := 0
		for _, m := range result.Applied {
			if m.Table == "bottom" && m.Kind == fk.MutationDelete {
				bottomDeletes++
			}
		}
		if bottomDeletes != 1 {
			t.Fatalf("bottom delete applied %d times, want exactly 1 merged mutation", bottomDeletes)
		}
	})

	t.Run("set null on distinct columns merges", func(t *testing.T) {
		db := newDB(t, diamondSchema(fk.ActionSetNull, fk.ActionSetNull))
		root, _, _, bottom := seedDiamond(t, db)
		if _, err := db.NewStatement().Delete("root", root).Execute(); err != nil {
			t.Fatalf("compatible SET NULL diamond failed: %v", err)
		}
		assertCount(t, db, "bottom", 1)
		assertRowValue(t, db, "bottom", bottom, "left_id", nil)
		assertRowValue(t, db, "bottom", bottom, "right_id", nil)
	})

	t.Run("incompatible SET DEFAULT values on one column conflict", func(t *testing.T) {
		// A single bottom column participates in two FK edges to two branch
		// tables; both branch rows share business key 20 so the same bottom row
		// is reached via both paths, demanding pid=7 and pid=9.
		schema := compileSchema(t,
			[]*fk.Table{
				{Name: "root", Columns: []string{"id"}, PrimaryKey: []string{"id"}},
				{Name: "branch_l", Columns: []string{"id", "root_id"}, PrimaryKey: []string{"id"}},
				{Name: "branch_r", Columns: []string{"id", "root_id"}, PrimaryKey: []string{"id"}},
				{Name: "bottom", Columns: []string{"id", "pid"}, PrimaryKey: []string{"id"}},
			},
			[]*fk.ForeignKey{
				{Name: "root_to_l", Table: "branch_l", Columns: []string{"root_id"}, RefTable: "root", RefColumns: []string{"id"}, OnDelete: fk.ActionCascade},
				{Name: "root_to_r", Table: "branch_r", Columns: []string{"root_id"}, RefTable: "root", RefColumns: []string{"id"}, OnDelete: fk.ActionCascade},
				{Name: "l_pid", Table: "bottom", Columns: []string{"pid"}, RefTable: "branch_l", RefColumns: []string{"id"}, OnDelete: fk.ActionSetDefault, Defaults: []any{7}},
				{Name: "r_pid", Table: "bottom", Columns: []string{"pid"}, RefTable: "branch_r", RefColumns: []string{"id"}, OnDelete: fk.ActionSetDefault, Defaults: []any{9}},
			},
		)
		db := newDB(t, schema)
		root := mustInsert(t, db, "root", map[string]any{"id": 1})
		mustInsert(t, db, "branch_l", map[string]any{"id": 20, "root_id": 1})
		mustInsert(t, db, "branch_r", map[string]any{"id": 20, "root_id": 1})
		bottom := mustInsert(t, db, "bottom", map[string]any{"id": 100, "pid": 20})

		_, err := db.NewStatement().Delete("root", root).Execute()
		if !errors.Is(err, fk.ErrConflict) {
			t.Fatalf("expected value conflict, got %v", err)
		}
		var conflict *fk.ConflictError
		if !errors.As(err, &conflict) || conflict.Table != "bottom" || conflict.RowID != bottom {
			t.Fatalf("unexpected conflict: %+v", err)
		}
		assertRowValue(t, db, "bottom", bottom, "pid", 20) // rolled back
		assertCount(t, db, "bottom", 1)
	})
}

// timingSchema builds the parent/child schema used for the RESTRICT vs
// NO ACTION contrast.
func timingSchema(action fk.Action) *fk.Schema {
	schema, err := fk.CompileSchema(
		[]*fk.Table{
			{Name: "parent", Columns: []string{"id"}, PrimaryKey: []string{"id"}},
			{Name: "child", Columns: []string{"id", "pid"}, PrimaryKey: []string{"id"}},
		},
		[]*fk.ForeignKey{{
			Name: "child_parent", Table: "child", Columns: []string{"pid"},
			RefTable: "parent", RefColumns: []string{"id"},
			OnDelete: action, OnUpdate: action,
		}},
	)
	if err != nil {
		panic(err)
	}
	return schema
}

// TestRestrictVsNoActionDeleteOrdering proves the timing distinction for
// coordinated in-statement parent/child deletion.
func TestRestrictVsNoActionDeleteOrdering(t *testing.T) {
	t.Run("NO ACTION accepts parent deleted before child in one statement", func(t *testing.T) {
		db := newDB(t, timingSchema(fk.ActionNoAction))
		parent := mustInsert(t, db, "parent", map[string]any{"id": 1})
		child := mustInsert(t, db, "child", map[string]any{"id": 10, "pid": 1})

		st := db.NewStatement().
			Delete("parent", parent).
			Delete("child", child)
		result, err := st.Execute()
		if err != nil {
			t.Fatalf("NO ACTION coordinated delete should pass at statement end: %v", err)
		}
		assertCount(t, db, "parent", 0)
		assertCount(t, db, "child", 0)
		if len(result.Applied) != 2 {
			t.Fatalf("applied %d mutations, want 2", len(result.Applied))
		}
	})

	t.Run("RESTRICT rejects parent-first ordering immediately and rolls back", func(t *testing.T) {
		db := newDB(t, timingSchema(fk.ActionRestrict))
		parent := mustInsert(t, db, "parent", map[string]any{"id": 1})
		child := mustInsert(t, db, "child", map[string]any{"id": 10, "pid": 1})

		st := db.NewStatement().
			Delete("parent", parent).
			Delete("child", child)
		_, err := st.Execute()
		if !errors.Is(err, fk.ErrRestrict) {
			t.Fatalf("RESTRICT parent-first error = %v, want ErrRestrict", err)
		}
		var restrictErr *fk.RestrictError
		if !errors.As(err, &restrictErr) {
			t.Fatalf("error %v is not *fk.RestrictError", err)
		}
		if restrictErr.ParentTable != "parent" || restrictErr.ParentID != parent ||
			restrictErr.ChildTable != "child" || restrictErr.ChildID != child ||
			restrictErr.EventName() != "DELETE" {
			t.Fatalf("unexpected restrict detail: %+v", restrictErr)
		}
		// Full rollback of the atomic statement.
		assertCount(t, db, "parent", 1)
		assertCount(t, db, "child", 1)
		assertRowValue(t, db, "child", child, "pid", 1)
	})

	t.Run("RESTRICT accepts child deleted before parent", func(t *testing.T) {
		db := newDB(t, timingSchema(fk.ActionRestrict))
		parent := mustInsert(t, db, "parent", map[string]any{"id": 1})
		child := mustInsert(t, db, "child", map[string]any{"id": 10, "pid": 1})

		st := db.NewStatement().
			Delete("child", child).
			Delete("parent", parent)
		if _, err := st.Execute(); err != nil {
			t.Fatalf("RESTRICT child-first ordering should pass: %v", err)
		}
		assertCount(t, db, "parent", 0)
		assertCount(t, db, "child", 0)
	})

	t.Run("NO ACTION still enforces at statement end when cleanup missing", func(t *testing.T) {
		db := newDB(t, timingSchema(fk.ActionNoAction))
		parent := mustInsert(t, db, "parent", map[string]any{"id": 1})
		child := mustInsert(t, db, "child", map[string]any{"id": 10, "pid": 1})

		err := db.Delete("parent", parent)
		if !errors.Is(err, fk.ErrFKViolation) {
			t.Fatalf("orphan after NO ACTION statement-end check: err=%v, want ErrFKViolation", err)
		}
		assertCount(t, db, "parent", 1)
		assertCount(t, db, "child", 1)
		assertRowValue(t, db, "child", child, "pid", 1)
	})
}

// TestRestrictVsNoActionKeySwap contrasts deferred end checking with immediate
// restriction for a coordinated key swap between two parents and their
// referencing children.
func TestRestrictVsNoActionKeySwap(t *testing.T) {
	swapStatement := func(db *fk.DB, p1, p2, c1, c2 fk.RowID) *fk.Statement {
		return db.NewStatement().
			Update("parent", p1, map[string]any{"id": 2}).
			Update("parent", p2, map[string]any{"id": 1}).
			Update("child", c1, map[string]any{"pid": 2}).
			Update("child", c2, map[string]any{"pid": 1})
	}

	t.Run("NO ACTION allows coordinated swap at statement end", func(t *testing.T) {
		db := newDB(t, timingSchema(fk.ActionNoAction))
		p1 := mustInsert(t, db, "parent", map[string]any{"id": 1})
		p2 := mustInsert(t, db, "parent", map[string]any{"id": 2})
		c1 := mustInsert(t, db, "child", map[string]any{"id": 10, "pid": 1})
		c2 := mustInsert(t, db, "child", map[string]any{"id": 20, "pid": 2})

		if _, err := swapStatement(db, p1, p2, c1, c2).Execute(); err != nil {
			t.Fatalf("NO ACTION key swap should succeed: %v", err)
		}
		assertRowValue(t, db, "parent", p1, "id", 2)
		assertRowValue(t, db, "parent", p2, "id", 1)
		assertRowValue(t, db, "child", c1, "pid", 2)
		assertRowValue(t, db, "child", c2, "pid", 1)
	})

	t.Run("RESTRICT rejects swap at first parent key change and rolls back", func(t *testing.T) {
		db := newDB(t, timingSchema(fk.ActionRestrict))
		p1 := mustInsert(t, db, "parent", map[string]any{"id": 1})
		p2 := mustInsert(t, db, "parent", map[string]any{"id": 2})
		c1 := mustInsert(t, db, "child", map[string]any{"id": 10, "pid": 1})
		c2 := mustInsert(t, db, "child", map[string]any{"id": 20, "pid": 2})

		_, err := swapStatement(db, p1, p2, c1, c2).Execute()
		if !errors.Is(err, fk.ErrRestrict) {
			t.Fatalf("RESTRICT swap error = %v, want ErrRestrict", err)
		}
		var restrictErr *fk.RestrictError
		if !errors.As(err, &restrictErr) || restrictErr.EventName() != "UPDATE" {
			t.Fatalf("swap error should be UPDATE RestrictError, got %+v", err)
		}
		// Rollback restores the original key arrangement.
		assertRowValue(t, db, "parent", p1, "id", 1)
		assertRowValue(t, db, "parent", p2, "id", 2)
		assertRowValue(t, db, "child", c1, "pid", 1)
		assertRowValue(t, db, "child", c2, "pid", 2)
	})
}

// TestCompositeUpdateCascadeChain verifies CASCADE UPDATE propagation through
// composite keys across three tables.
func TestCompositeUpdateCascadeChain(t *testing.T) {
	schema := compileSchema(t,
		[]*fk.Table{
			{Name: "org", Columns: []string{"tenant", "code", "name"}, PrimaryKey: []string{"tenant", "code"}},
			{Name: "dept", Columns: []string{"tenant", "code", "name"}, PrimaryKey: []string{"tenant", "code"}},
			{Name: "emp", Columns: []string{"id", "tenant", "dept_code"}, PrimaryKey: []string{"id"}},
		},
		[]*fk.ForeignKey{
			{Name: "org_dept", Table: "dept", Columns: []string{"tenant", "code"}, RefTable: "org", RefColumns: []string{"tenant", "code"}, OnUpdate: fk.ActionCascade},
			{Name: "dept_emp", Table: "emp", Columns: []string{"tenant", "dept_code"}, RefTable: "dept", RefColumns: []string{"tenant", "code"}, OnUpdate: fk.ActionCascade},
		},
	)
	db := newDB(t, schema)
	org := mustInsert(t, db, "org", map[string]any{"tenant": "t1", "code": "O1", "name": "org"})
	dept := mustInsert(t, db, "dept", map[string]any{"tenant": "t1", "code": "O1", "name": "dept"})
	emp := mustInsert(t, db, "emp", map[string]any{"id": 1, "tenant": "t1", "dept_code": "O1"})

	if err := db.Update("org", org, map[string]any{"code": "O2"}); err != nil {
		t.Fatalf("composite update cascade: %v", err)
	}
	assertRowValue(t, db, "org", org, "code", "O2")
	assertRowValue(t, db, "dept", dept, "code", "O2")
	assertRowValue(t, db, "emp", emp, "dept_code", "O2")
	assertRowValue(t, db, "emp", emp, "tenant", "t1")
}

// TestSetDefaultCascade verifies SET DEFAULT replacement against an anchor
// parent row carrying the default key.
func TestSetDefaultCascade(t *testing.T) {
	schema := compileSchema(t,
		[]*fk.Table{
			{Name: "parent", Columns: []string{"id"}, PrimaryKey: []string{"id"}},
			{Name: "child", Columns: []string{"id", "pid"}, PrimaryKey: []string{"id"}},
		},
		[]*fk.ForeignKey{{
			Name: "child_parent_default", Table: "child", Columns: []string{"pid"},
			RefTable: "parent", RefColumns: []string{"id"},
			OnDelete: fk.ActionSetDefault, Defaults: []any{0},
		}},
	)
	db := newDB(t, schema)
	defaultParent := mustInsert(t, db, "parent", map[string]any{"id": 0})
	parent := mustInsert(t, db, "parent", map[string]any{"id": 1})
	child := mustInsert(t, db, "child", map[string]any{"id": 10, "pid": 1})

	if err := db.Delete("parent", parent); err != nil {
		t.Fatalf("SET DEFAULT cascade: %v", err)
	}
	assertRowValue(t, db, "child", child, "pid", 0)
	if _, ok := db.Row("parent", defaultParent); !ok {
		t.Fatal("default anchor parent must remain")
	}
}

// TestEvaluatePlanInspection checks that Evaluate exposes the ordered closure
// and provenance without mutating state.
func TestEvaluatePlanInspection(t *testing.T) {
	schema := compileSchema(t,
		[]*fk.Table{{Name: "node", Columns: []string{"id", "parent_id"}, PrimaryKey: []string{"id"}}},
		[]*fk.ForeignKey{{
			Name: "node_parent", Table: "node", Columns: []string{"parent_id"},
			RefTable: "node", RefColumns: []string{"id"}, OnDelete: fk.ActionCascade,
		}},
	)
	db := newDB(t, schema)
	root := mustInsert(t, db, "node", map[string]any{"id": 1, "parent_id": nil})
	mustInsert(t, db, "node", map[string]any{"id": 2, "parent_id": 1})
	grandchild := mustInsert(t, db, "node", map[string]any{"id": 3, "parent_id": 2})

	plan, err := db.NewStatement().Delete("node", root).Evaluate()
	if err != nil {
		t.Fatalf("Evaluate: %v", err)
	}
	if len(plan.Mutations) != 3 {
		t.Fatalf("plan has %d mutations, want 3: %+v", len(plan.Mutations), plan.Mutations)
	}
	if !plan.Mutations[0].Root || plan.Mutations[0].RowID != root {
		t.Fatalf("first plan mutation should be root %d, got %+v", root, plan.Mutations[0])
	}
	if plan.Mutations[len(plan.Mutations)-1].RowID != grandchild {
		t.Fatalf("last plan mutation should be grandchild %d", grandchild)
	}
	for _, m := range plan.Mutations {
		if m.Kind != fk.MutationDelete || len(m.Paths) == 0 {
			t.Fatalf("unexpected plan mutation: %+v", m)
		}
	}
	// Evaluate is read-only.
	assertCount(t, db, "node", 3)
}

// TestSchemaValidation covers definition-time rejection of malformed schemas.
func TestSchemaValidation(t *testing.T) {
	validTable := &fk.Table{Name: "t", Columns: []string{"id"}, PrimaryKey: []string{"id"}}
	cases := []struct {
		name   string
		tables []*fk.Table
		fks    []*fk.ForeignKey
	}{
		{"unknown child table", []*fk.Table{validTable}, []*fk.ForeignKey{{Table: "nope", Columns: []string{"id"}, RefTable: "t", RefColumns: []string{"id"}}}},
		{"unknown parent table", []*fk.Table{validTable}, []*fk.ForeignKey{{Table: "t", Columns: []string{"id"}, RefTable: "nope", RefColumns: []string{"id"}}}},
		{"column count mismatch", []*fk.Table{validTable}, []*fk.ForeignKey{{Table: "t", Columns: []string{"id", "x"}, RefTable: "t", RefColumns: []string{"id"}}}},
		{"unknown action", []*fk.Table{validTable}, []*fk.ForeignKey{{Table: "t", Columns: []string{"id"}, RefTable: "t", RefColumns: []string{"id"}, OnDelete: fk.Action("BOGUS")}}},
		{"default count mismatch", []*fk.Table{validTable}, []*fk.ForeignKey{{Table: "t", Columns: []string{"id"}, RefTable: "t", RefColumns: []string{"id"}, OnDelete: fk.ActionSetDefault, Defaults: []any{1, 2}}}},
		{"duplicate table", []*fk.Table{validTable, {Name: "t"}}, nil},
		{"unknown column metadata", []*fk.Table{{Name: "t", Columns: []string{"id"}}, {Name: "u", Columns: []string{"id"}}},
			[]*fk.ForeignKey{{Table: "u", Columns: []string{"missing"}, RefTable: "t", RefColumns: []string{"id"}}}},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			_, err := fk.CompileSchema(tc.tables, tc.fks)
			if !errors.Is(err, fk.ErrInvalidSchema) {
				t.Fatalf("CompileSchema err = %v, want ErrInvalidSchema", err)
			}
		})
	}
}

// TestRowNotFound verifies missing root targets are reported and do not touch
// state.
func TestRowNotFound(t *testing.T) {
	db := newDB(t, timingSchema(fk.ActionCascade))
	if err := db.Delete("parent", 99999); !errors.Is(err, fk.ErrRowNotFound) {
		t.Fatalf("delete missing row err = %v, want ErrRowNotFound", err)
	}
	if _, err := db.Insert("missing_table", map[string]any{"id": 1}); !errors.Is(err, fk.ErrTableNotFound) {
		t.Fatalf("insert into missing table err = %v, want ErrTableNotFound", err)
	}
}

// TestPrimaryKeyViolationRollsBack verifies the statement-end uniqueness
// backstop and atomic rollback for duplicate primary keys.
func TestPrimaryKeyViolationRollsBack(t *testing.T) {
	schema := compileSchema(t,
		[]*fk.Table{{Name: "t", Columns: []string{"id", "name"}, PrimaryKey: []string{"id"}}},
		nil,
	)
	db := newDB(t, schema)
	if names := db.TableNames(); len(names) != 1 || names[0] != "t" || db.Schema() == nil {
		t.Fatalf("unexpected schema accessors: %v", names)
	}

	st := db.NewStatement()
	st.Insert("t", map[string]any{"id": 1, "name": "a"})
	st.Insert("t", map[string]any{"id": 1, "name": "b"})
	if st.Len() != 2 || len(st.LastInsertIDs()) != 2 {
		t.Fatalf("statement staging accessors returned unexpected state: len=%d ids=%v", st.Len(), st.LastInsertIDs())
	}
	_, err := st.Execute()
	if !errors.Is(err, fk.ErrPKViolation) {
		t.Fatalf("duplicate PK batch err = %v, want ErrPKViolation", err)
	}
	assertCount(t, db, "t", 0) // whole batch rolled back

	mustInsert(t, db, "t", map[string]any{"id": 1, "name": "a"})
	_, err = db.Insert("t", map[string]any{"id": 1, "name": "dup"})
	if !errors.Is(err, fk.ErrPKViolation) {
		t.Fatalf("second insert with duplicate PK err = %v, want ErrPKViolation", err)
	}
	assertCount(t, db, "t", 1)
	assertRowValue(t, db, "t", db.Rows("t")[0].ID, "name", "a")
}
