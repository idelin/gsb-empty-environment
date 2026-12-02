package datalog

import "testing"

func TestEdgeCases(t *testing.T) {
	t.Run("constant head", func(t *testing.T) {
		prog, err := ParseProgram(`
			person(alice). person(bob).
			flag(ok, X) :- person(X).
		`)
		if err != nil {
			t.Fatal(err)
		}
		db, _, _, _ := runBoth(t, prog, nil)
		assertSameFacts(t, db, map[string][]Tuple{
			"flag": {{"ok", "alice"}, {"ok", "bob"}},
		})
	})

	t.Run("empty program", func(t *testing.T) {
		c, err := Compile(nil)
		if err != nil {
			t.Fatal(err)
		}
		db, stats, err := c.Eval(nil)
		if err != nil {
			t.Fatal(err)
		}
		if len(db) != 0 || stats.Probes != 0 {
			t.Fatalf("empty program produced work: %+v", stats)
		}
	})

	t.Run("duplicate facts dedup", func(t *testing.T) {
		prog, _ := ParseProgram(`
			f(1). f(1). f(2).
		`)
		db, _, _, _ := runBoth(t, prog, nil)
		if got := Query(db, "f"); len(got) != 2 {
			t.Fatalf("got %v", got)
		}
	})

	t.Run("negation with existential var", func(t *testing.T) {
		prog, err := ParseProgram(`
			node(a). node(b).
			edge(a, b).
			sink(X) :- node(X), !edge(X, Y).
		`)
		if err != nil {
			t.Fatal(err)
		}
		db, _, _, _ := runBoth(t, prog, nil)
		assertSameFacts(t, db, map[string][]Tuple{"sink": {{"b"}}})
	})

	t.Run("wrong arity EDB rejected", func(t *testing.T) {
		prog, _ := ParseProgram(`q(X) :- e(X).`)
		c, err := prog.Compile()
		if err != nil {
			t.Fatal(err)
		}
		_, _, err = c.Eval(map[string][]Tuple{"e": {{1, 2}}})
		if err == nil {
			t.Fatal("expected arity error")
		}
	})
}
