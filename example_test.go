package flowspec_test

import (
	"fmt"

	flowspec "prescreen.local/ps-f45b89e8de"
)

// ExampleEndToEnd demonstrates building, validating, ordering and classifying
// Flow Spec rules against a unicast RIB.
func Example() {
	rib := flowspec.NewRIB()
	_ = rib.Add(flowspec.UniRoute{Prefix: flowspec.MustPrefix("10.0.0.0/8"), OriginAS: 65001})
	validator := flowspec.NewValidator(rib)

	discard := flowspec.NewRule(flowspec.AFIIPv4, 65001,
		flowspec.PrefixComponent(flowspec.TypeDstPrefix, flowspec.MustPrefix("10.0.0.0/8")),
		flowspec.ScalarComponent(flowspec.TypeDstPort, flowspec.Eq(flowspec.Scalar(22, 2))),
	).WithID("block-ssh").WithActions(flowspec.TrafficRateEC(0))

	mark := flowspec.NewRule(flowspec.AFIIPv4, 65001,
		flowspec.PrefixComponent(flowspec.TypeDstPrefix, flowspec.MustPrefix("10.0.0.0/8")),
	).WithID("mark-dscp").WithActions(flowspec.TrafficMarkingEC(46)) // non-terminal

	engine := flowspec.Compile([]*flowspec.Rule{mark, discard}, validator)

	decision := engine.Classify(flowspec.Packet{
		DstAddr:  flowspec.MustPrefix("10.1.2.3/32").Addr(),
		HasPorts: true,
		DstPort:  22,
	})

	fmt.Println(decision.Verdict == flowspec.VerdictDiscard)
	fmt.Println(len(engine.Invalid()) == 0)
	// Output:
	// true
	// true
}
