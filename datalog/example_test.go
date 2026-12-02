package datalog_test

import (
	"fmt"

	"prescreen.local/ps-d6ccfc3e15/datalog"
)

func Example() {
	program, err := datalog.ParseProgram(`
		edge(1, 2). edge(2, 3). edge(3, 4).
		path(X, Y) :- edge(X, Y).
		path(X, Y) :- edge(X, Z), path(Z, Y).
	`)
	if err != nil {
		panic(err)
	}

	compiled, err := program.Compile()
	if err != nil {
		panic(err)
	}

	db, stats, err := compiled.Eval(nil)
	if err != nil {
		panic(err)
	}

	for _, fact := range datalog.Query(db, "path") {
		fmt.Println(fact)
	}
	fmt.Println("rounds:", stats.Rounds)
	// Output:
	// [1 2]
	// [1 3]
	// [1 4]
	// [2 3]
	// [2 4]
	// [3 4]
	// rounds: 5
}

func ExampleCompile() {
	program, err := datalog.ParseProgram(`
		base(a).
		p(X) :- !p(X), base(X).
	`)
	if err != nil {
		panic(err)
	}
	_, err = program.Compile()
	fmt.Println(err)
	// Output:
	// non-stratifiable program: SCC [p] contains negative edge p -> !p
}
