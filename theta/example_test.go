package theta_test

import (
	"fmt"

	theta "prescreen.local/ps-9e30909d60/theta"
)

// ExampleSketch demonstrates exact small-set algebra and the estimate API.
func ExampleSketch() {
	a := theta.New(4) // k = 16
	for _, user := range []string{"alice", "bob", "carol", "dave"} {
		a.UpdateString(user)
	}
	b := theta.New(4)
	for _, user := range []string{"carol", "dave", "erin", "frank"} {
		b.UpdateString(user)
	}

	union := theta.Union(a, b)
	intersection := theta.Intersection(a, b)
	difference := theta.AnotB(a, b)

	fmt.Printf("union=%d intersection=%d aMinusB=%d\n",
		int(union.Estimate()), int(intersection.Estimate()), int(difference.Estimate()))

	lo, hi := a.ConfidenceInterval(2)
	fmt.Printf("a estimate=%d exact=%d bounds=[%.0f,%.0f]\n",
		int(a.Estimate()), a.Count(), lo, hi)

	// Output:
	// union=6 intersection=2 aMinusB=2
	// a estimate=4 exact=4 bounds=[4,4]
}

// ExampleSketch_MarshalBinary shows compact serialization and round trip.
func ExampleSketch_MarshalBinary() {
	s := theta.New(8)
	s.UpdateString("shard-1")
	s.UpdateString("shard-2")
	data, err := s.MarshalBinary()
	if err != nil {
		panic(err)
	}
	restored, err := theta.Deserialize(data)
	if err != nil {
		panic(err)
	}
	fmt.Println(restored.Count(), restored.Estimate())
	// Output: 2 2
}
