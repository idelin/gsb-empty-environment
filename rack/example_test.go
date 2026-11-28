package rack_test

import (
	"fmt"
	"time"

	"prescreen.local/ps-0eb0aa9eba/rack"
)

func ExampleDetector() {
	d := rack.New(rack.DefaultConfig())
	base := time.Unix(1_700_000_000, 0)
	d.SetRTT(100*time.Millisecond, 100*time.Millisecond)

	a := d.Send(1_000, 1_100, base)
	b := d.Send(1_100, 1_200, base.Add(10*time.Millisecond))

	// B is SACKed, so A is known to have been sent earlier and not
	// delivered.  With an initial reo_wnd of zero, RACK declares it lost.
	result := d.OnSACK([]rack.SACKBlock{{Start: b.Seq, End: b.EndSeq}},
		base.Add(20*time.Millisecond))

	fmt.Println(len(result.Lost), a.Lost)
	// Output: 1 true
}
