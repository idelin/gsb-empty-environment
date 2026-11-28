package dra_test

import (
	"fmt"

	dra "prescreen.local/ps-6c8322d357/dra"
)

func ExampleSolveNode() {
	node := dra.Node{
		Name: "node-a",
		Slices: []dra.ResourceSlice{{
			Name:           "gpu-slice",
			Pool:           "gpu-pool",
			SharedCounters: map[string]int64{"compute": 4},
			Devices: []dra.Device{
				{
					Name: "gpu-a100",
					Attributes: map[string]dra.Attribute{
						"model":  dra.StringAttr("A100"),
						"driver": dra.SemverAttr("550.54.14"),
					},
					ConsumesCounters: map[string]int64{"compute": 1},
				},
				{
					Name: "gpu-h100",
					Attributes: map[string]dra.Attribute{
						"model":  dra.StringAttr("H100"),
						"driver": dra.SemverAttr("560.1.0"),
					},
					ConsumesCounters: map[string]int64{"compute": 2},
				},
			},
		}},
	}
	claim := &dra.ResourceClaim{
		Name: "example",
		Requests: []dra.Request{{
			Name:      "gpu",
			Count:     1,
			Selectors: []string{`model in ["A100", "H100"] && driver >= semver("550.0.0")`},
		}},
	}

	result, err := dra.SolveNode(node, claim, nil)
	if err != nil {
		fmt.Println("error:", err)
		return
	}
	for _, req := range result.Requests {
		for _, dev := range req.Devices {
			fmt.Printf("%s: %s/%s\n", req.Request, dev.Pool, dev.Device)
		}
	}
	for _, usage := range result.SharedCounters {
		fmt.Printf("%s: consumed=%d remaining=%d\n", usage.Counter, usage.ConsumedByClaim, usage.Remaining)
	}
	// Output:
	// gpu: gpu-pool/gpu-a100
	// compute: consumed=1 remaining=3
}
