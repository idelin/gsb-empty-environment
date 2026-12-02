package fkcascade_test

import (
	"fmt"

	fk "prescreen.local/ps-69bcd10db0/fkcascade"
)

// ExampleStatement_cascade shows a self-contained cascade evaluation: deleting
// a department cascades to its employees through a composite-free foreign
// key graph.
func ExampleStatement_cascade() {
	schema, err := fk.CompileSchema(
		[]*fk.Table{
			{Name: "dept", Columns: []string{"id"}, PrimaryKey: []string{"id"}},
			{Name: "emp", Columns: []string{"id", "dept_id"}, PrimaryKey: []string{"id"}},
		},
		[]*fk.ForeignKey{{
			Name:       "emp_dept",
			Table:      "emp",
			Columns:    []string{"dept_id"},
			RefTable:   "dept",
			RefColumns: []string{"id"},
			OnDelete:   fk.ActionCascade,
		}},
	)
	if err != nil {
		panic(err)
	}
	db, err := fk.NewDB(schema)
	if err != nil {
		panic(err)
	}
	dept, err := db.Insert("dept", map[string]any{"id": 1})
	if err != nil {
		panic(err)
	}
	if _, err := db.Insert("emp", map[string]any{"id": 10, "dept_id": 1}); err != nil {
		panic(err)
	}
	if _, err := db.Insert("emp", map[string]any{"id": 11, "dept_id": 1}); err != nil {
		panic(err)
	}

	if err := db.Delete("dept", dept); err != nil {
		panic(err)
	}
	fmt.Printf("depts=%d emps=%d\n", db.Count("dept"), db.Count("emp"))
	// Output: depts=0 emps=0
}

// ExampleStatement_conflict shows diamond conflict interception: the same
// row is demanded DELETE through one path and SET NULL through another, so
// the statement is aborted and the database is rolled back.
func ExampleStatement_conflict() {
	schema, err := fk.CompileSchema(
		[]*fk.Table{
			{Name: "root", Columns: []string{"id"}, PrimaryKey: []string{"id"}},
			{Name: "left", Columns: []string{"id", "root_id"}, PrimaryKey: []string{"id"}},
			{Name: "right", Columns: []string{"id", "root_id"}, PrimaryKey: []string{"id"}},
			{Name: "bottom", Columns: []string{"id", "left_id", "right_id"}, PrimaryKey: []string{"id"}},
		},
		[]*fk.ForeignKey{
			{Name: "root_left", Table: "left", Columns: []string{"root_id"}, RefTable: "root", RefColumns: []string{"id"}, OnDelete: fk.ActionCascade},
			{Name: "root_right", Table: "right", Columns: []string{"root_id"}, RefTable: "root", RefColumns: []string{"id"}, OnDelete: fk.ActionCascade},
			{Name: "left_bottom", Table: "bottom", Columns: []string{"left_id"}, RefTable: "left", RefColumns: []string{"id"}, OnDelete: fk.ActionCascade},
			{Name: "right_bottom", Table: "bottom", Columns: []string{"right_id"}, RefTable: "right", RefColumns: []string{"id"}, OnDelete: fk.ActionSetNull},
		},
	)
	if err != nil {
		panic(err)
	}
	db, _ := fk.NewDB(schema)
	root, _ := db.Insert("root", map[string]any{"id": 1})
	_, _ = db.Insert("left", map[string]any{"id": 10, "root_id": 1})
	_, _ = db.Insert("right", map[string]any{"id": 20, "root_id": 1})
	_, _ = db.Insert("bottom", map[string]any{"id": 100, "left_id": 10, "right_id": 20})

	_, err = db.NewStatement().Delete("root", root).Execute()
	if fkErr, ok := err.(*fk.ConflictError); ok {
		fmt.Printf("conflict on %s#%d\n", fkErr.Table, fkErr.RowID)
	}
	fmt.Printf("bottom rows after rollback=%d\n", db.Count("bottom"))
	// Output:
	// conflict on bottom#4
	// bottom rows after rollback=1
}
