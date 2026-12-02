package admissionkit_test

import (
	"fmt"

	"prescreen.local/ps-ce14ee4f3d/quota"
	"prescreen.local/ps-ce14ee4f3d/resource"
)

// ExampleAdmissionPipeline demonstrates the full admission sequence:
// LimitRange defaulting + validation first, then atomic quota arbitration.
func Example_admissionPipeline() {
	pod := &resource.Pod{
		UID:       "pod-1",
		Namespace: "team-a",
		Spec: resource.PodSpec{
			Containers: []resource.Container{{
				Name: "app",
				Resources: resource.ResourceRequirements{
					Limits: resource.ResourceList{resource.CPU: resource.MustParse("2")},
				},
			}},
			InitContainers: []resource.Container{{
				Name: "setup",
				Resources: resource.ResourceRequirements{
					Requests: resource.ResourceList{resource.CPU: resource.MustParse("3")},
					Limits:   resource.ResourceList{resource.CPU: resource.MustParse("3")},
				},
			}},
		},
	}

	// 1. LimitRange: explicit limit derives the request.
	limits := []resource.LimitRange{{
		Name: "defaults",
		Items: []resource.LimitRangeItem{{
			Type:    resource.LimitTypeContainer,
			Default: resource.ResourceList{resource.CPU: resource.MustParse("500m")},
		}},
	}}
	if err := resource.ApplyLimitRanges(pod, limits); err != nil {
		panic(err)
	}
	fmt.Println("app request cpu:", pod.Spec.Containers[0].Resources.Requests[resource.CPU])

	// 2. Effective usage picks the init-container peak (3 > 2).
	effective := resource.EffectivePodRequests(pod)
	fmt.Println("effective cpu:", effective[resource.CPU])

	// 3. Atomic quota reservation.
	manager := quota.NewManager()
	_ = manager.AddQuota(quota.ResourceQuota{
		Name:   "team-a-cpu",
		Hard:   resource.ResourceList{resource.CPU: resource.MustParse("4")},
		Scopes: []string{quota.ScopeNotTerminating, quota.ScopeNotBestEffort},
	})
	decision, err := manager.Admit(pod)
	if err != nil {
		panic(err)
	}
	fmt.Println("admitted:", decision.Allowed)

	// 4. Deletion releases the reservation.
	if _, err := manager.Release(pod.UID); err != nil {
		panic(err)
	}
	fmt.Println("ledger consistent:", manager.LedgerConsistent())

	// Output:
	// app request cpu: 2
	// effective cpu: 3
	// admitted: true
	// ledger consistent: true
}
