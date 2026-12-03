package resize_test

import (
	"context"
	"fmt"
	"log"

	"prescreen.local/ps-140c8dec65/resize"
)

// ExampleManager demonstrates a complete in-place resize admission and hot
// apply flow against the in-memory runtime.
func ExampleManager() {
	rt := resize.NewFakeRuntime()
	mgr := resize.NewManager(resize.Config{
		NodeName: "node-a",
		Capacity: resize.Resources{CPUMillis: 4000, MemoryBytes: 2 * 1024 * 1024 * 1024},
		Runtime:  rt,
	})

	initial := resize.ResourceRequirements{
		Requests: resize.Resources{CPUMillis: 100, MemoryBytes: 128 * 1024 * 1024},
		Limits:   resize.Resources{CPUMillis: 100, MemoryBytes: 128 * 1024 * 1024},
	}
	spec := resize.PodSpec{
		PodUID: "pod-uid-1", Namespace: "default", Name: "web", NodeName: "node-a",
		Containers: []resize.ContainerSpec{{
			Name: "web", ContainerID: "web-cid", Image: "nginx:1.27",
			Resources: initial, Policy: resize.PolicyNotRequired,
		}},
	}
	if _, err := mgr.RegisterPod(resize.PodRegistration{Key: "pod-uid-1", Spec: spec}); err != nil {
		log.Fatal(err)
	}

	desired := spec
	desired.Containers = []resize.ContainerSpec{{
		Name: "web", ContainerID: "web-cid", Image: "nginx:1.27",
		Resources: resize.ResourceRequirements{
			Requests: resize.Resources{CPUMillis: 250, MemoryBytes: 256 * 1024 * 1024},
			Limits:   resize.Resources{CPUMillis: 250, MemoryBytes: 256 * 1024 * 1024},
		},
		Policy: resize.PolicyNotRequired,
	}}

	result, err := mgr.SubmitResize(context.Background(), resize.ResizeRequest{
		PodKey:   "pod-uid-1",
		Proposed: desired,
	})
	if err != nil {
		log.Fatal(err)
	}
	cur, _ := rt.CurrentResources("web-cid")
	fmt.Println(result.Phase)
	fmt.Println(cur.Limits.CPUMillis)
	fmt.Println(rt.RestartCount("web-cid"))

	// Output:
	// Completed
	// 250
	// 0
}
