package indexsplit

import (
	"runtime"
	"sync"
	"sync/atomic"
)

func encodeOrderNibbles(order []int) uint64 {
	var encoded uint64
	for i, txIndex := range order {
		encoded |= uint64(txIndex) << (4 * i)
	}
	return encoded
}

func decodeOrderNibbles(n int, encoded uint64) []int {
	order := make([]int, n)
	for i := 0; i < n; i++ {
		order[i] = int((encoded >> (4 * i)) & 0x0f)
	}
	return order
}

// findBadExtensionParallel enumerates all extensions and evaluates them in
// parallel. It returns one bad complete extension when one exists. The search
// algorithm only needs a counterexample, so the selected witness may vary.
func findBadExtensionParallel(reference *ReferenceSet, order Order) ([]int, bool, int) {
	n := len(reference.Batch.Transactions)
	var encodedOrders []uint64
	ForEachExtension(n, order.Edges, func(candidate []int) bool {
		encodedOrders = append(encodedOrders, encodeOrderNibbles(candidate))
		return false
	})
	total := len(encodedOrders)
	if total == 0 {
		return nil, false, 0
	}

	workerCount := runtime.GOMAXPROCS(0)
	if workerCount > total {
		workerCount = total
	}
	if workerCount < 1 {
		workerCount = 1
	}

	var found atomic.Bool
	var badKey atomic.Uint64
	var waitGroup sync.WaitGroup
	chunkSize := (total + workerCount - 1) / workerCount

	for worker := 0; worker < workerCount; worker++ {
		start := worker * chunkSize
		end := start + chunkSize
		if end > total {
			end = total
		}
		if start >= end {
			continue
		}
		waitGroup.Add(1)
		go func(start, end int) {
			defer waitGroup.Done()
			for index := start; index < end; index++ {
				if found.Load() {
					return
				}
				candidate := decodeOrderNibbles(n, encodedOrders[index])
				if !reference.OrderEquivalentFast(candidate) {
					badKey.Store(encodedOrders[index])
					found.Store(true)
					return
				}
			}
		}(start, end)
	}
	waitGroup.Wait()

	if !found.Load() {
		return nil, false, total
	}
	return decodeOrderNibbles(n, badKey.Load()), true, total
}
