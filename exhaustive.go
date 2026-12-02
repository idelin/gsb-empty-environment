package indexsplit

// EnumeratePermutations returns all n! transaction orders in lexicographic
// order. Components are bounded to ten transactions by the task constraints.
func EnumeratePermutations(n int) [][]int {
	if n < 0 {
		return nil
	}
	if n == 0 {
		return [][]int{{}}
	}
	var result [][]int
	path := make([]int, 0, n)
	used := make([]bool, n)
	var generate func()
	generate = func() {
		if len(path) == n {
			result = append(result, append([]int(nil), path...))
			return
		}
		for txIndex := 0; txIndex < n; txIndex++ {
			if used[txIndex] {
				continue
			}
			used[txIndex] = true
			path = append(path, txIndex)
			generate()
			path = path[:len(path)-1]
			used[txIndex] = false
		}
	}
	generate()
	return result
}

// ExhaustiveBadOrder is one permutation that differs from the original batch.
type ExhaustiveBadOrder struct {
	Order []int
	Run   []*Run
}

// ExhaustiveCheck evaluates every complete permutation on every candidate
// initial table and returns all bad orders. It is the independent brute-force
// reference used by the package tests.
func ExhaustiveCheck(reference *ReferenceSet) ([]ExhaustiveBadOrder, int, error) {
	n := len(reference.Batch.Transactions)
	var bad []ExhaustiveBadOrder
	total := 0
	for _, order := range EnumeratePermutations(n) {
		total++
		runs, err := reference.EvaluateOrder(order)
		if err != nil {
			return nil, total, err
		}
		if !RunsEquivalent(reference.Runs, runs) {
			bad = append(bad, ExhaustiveBadOrder{Order: order, Run: runs})
		}
	}
	return bad, total, nil
}
