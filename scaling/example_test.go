package scaling_test

import (
	"fmt"
	"time"

	"prescreen.local/ps-233042baa9/scaling"
)

// ExampleMachine_Reconcile 演示 Zero-to-One 激活、冷却窗防抖与到期归零的完整节拍。
func ExampleMachine_Reconcile() {
	cfg := scaling.DefaultConfig()
	cfg.MaxReplicaCount = 10
	cfg.CooldownPeriod = 60 * time.Second
	machine, err := scaling.NewMachine(cfg)
	if err != nil {
		panic(err)
	}

	t0 := time.Unix(0, 0)
	active := []scaling.Result{
		{Sample: scaling.Sample{Name: "queue-depth", IsActive: true, Value: 250, TargetValue: 50}},
	}
	first := machine.Reconcile(scaling.ReconcileInput{Now: t0, CurrentReplicas: 0, Results: active})
	fmt.Println(first.Action, first.TargetReplicas)

	inactive := []scaling.Result{
		{Sample: scaling.Sample{Name: "queue-depth", IsActive: false, Value: 0, TargetValue: 50}},
	}
	// 首次 Inactive 发生在 t0+10s，冷却截止点为 t0+70s；窗口内保持 5 副本。
	cooling := machine.Reconcile(scaling.ReconcileInput{
		Now: t0.Add(10 * time.Second), CurrentReplicas: 5, Results: inactive,
	})
	fmt.Println(cooling.Action, cooling.TargetReplicas)

	// 恰好越过冷却截止点（边界含等号），放行 Scale-to-Zero。
	expired := machine.Reconcile(scaling.ReconcileInput{
		Now: t0.Add(70 * time.Second), CurrentReplicas: 5, Results: inactive,
	})
	fmt.Println(expired.Action, expired.TargetReplicas)

	// Output:
	// Activate 5
	// Hold 5
	// ScaleDown 0
}

// ExamplePlanScaledJobs 演示 ScaledJob 扣除 Running 作业后的起跑配额算术。
func ExamplePlanScaledJobs() {
	plan, err := scaling.PlanScaledJobs(scaling.JobQuotaInput{
		QueueDepth:   1000,
		TargetLength: 100,
		MaxJobs:      8,
		Running:      3,
	})
	if err != nil {
		panic(err)
	}
	fmt.Println(plan.RawDesired, plan.DesiredTotal, plan.StartCount)

	// Output:
	// 10 8 5
}
