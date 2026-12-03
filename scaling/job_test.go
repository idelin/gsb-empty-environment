package scaling_test

import (
	"errors"
	"testing"

	"prescreen.local/ps-233042baa9/scaling"
)

// TestScaledJobRunningDeduction 是批处理并发扣除的核心稳定性测试：
// 期望 Job 数由积压/target 向上取整，新起跑数必须扣除集群 Running
// （及 Pending）并受 MaxJobs 槽位钳位。
func TestScaledJobRunningDeduction(t *testing.T) {
	// 头条场景：积压 1000、每 Job 处理 100 -> 期望 10；并行上限 8；
	// 集群已有 3 个 Running -> 总目标被钳到 8，缺口 5，剩余槽位 5 -> 起跑 5。
	plan := mustPlanJobs(t, scaling.JobQuotaInput{
		QueueDepth: 1000, TargetLength: 100, MaxJobs: 8, Running: 3,
	})
	if plan.RawDesired != 10 || plan.DesiredTotal != 8 {
		t.Fatalf("desired raw=%d total=%d, want 10/8", plan.RawDesired, plan.DesiredTotal)
	}
	if plan.InFlight != 3 || plan.FreeSlots != 5 || plan.Demand != 5 {
		t.Fatalf("quota bookkeeping inFlight=%d free=%d demand=%d, want 3/5/5",
			plan.InFlight, plan.FreeSlots, plan.Demand)
	}
	if plan.StartCount != 5 {
		t.Fatalf("StartCount = %d, want 5 (must deduct 3 Running, not start naive 10)", plan.StartCount)
	}

	// 不应重复过量起跑：期望 10、上限 20、已有 6 Running + 2 Pending ->
	// 在途 8，缺口 2，槽位 12 -> 只起跑 2。
	plan2 := mustPlanJobs(t, scaling.JobQuotaInput{
		QueueDepth: 1000, TargetLength: 100, MaxJobs: 20, Running: 6, Pending: 2,
	})
	if plan2.StartCount != 2 || plan2.InFlight != 8 || plan2.FreeSlots != 12 {
		t.Fatalf("pending-deduction plan = %+v, want start=2 inFlight=8 free=12", plan2)
	}

	// 集群 Running 已满足期望：缺口为 0，绝不再起跑。
	plan3 := mustPlanJobs(t, scaling.JobQuotaInput{
		QueueDepth: 250, TargetLength: 100, MaxJobs: 20, Running: 6, Pending: 2,
	})
	if plan3.RawDesired != 3 || plan3.StartCount != 0 || plan3.Demand != 0 {
		t.Fatalf("satisfied plan = %+v, want raw=3 start=0", plan3)
	}

	// 积压极大触发 MaxJobs 钳位，且 Running 占满槽位 -> 0 起跑。
	plan4 := mustPlanJobs(t, scaling.JobQuotaInput{
		QueueDepth: 1_000_000, TargetLength: 10, MaxJobs: 10, Running: 10,
	})
	if plan4.DesiredTotal != 10 || plan4.StartCount != 0 || plan4.FreeSlots != 0 {
		t.Fatalf("saturated plan = %+v, want total=10 start=0 free=0", plan4)
	}

	// 集群已超发（Running > MaxJobs）：记录 overshoot，仍不起跑。
	plan5 := mustPlanJobs(t, scaling.JobQuotaInput{
		QueueDepth: 100, TargetLength: 10, MaxJobs: 10, Running: 12,
	})
	if plan5.StartCount != 0 || plan5.Overshoot != 2 || plan5.FreeSlots != 0 {
		t.Fatalf("overshoot plan = %+v, want start=0 overshoot=2 free=0", plan5)
	}

	// 空队列 + MinJobs=2：维持最小并行基线（Running=0 时起跑 2）。
	plan6 := mustPlanJobs(t, scaling.JobQuotaInput{
		QueueDepth: 0, TargetLength: 100, MaxJobs: 20, MinJobs: 2,
	})
	if plan6.RawDesired != 0 || plan6.DesiredTotal != 2 || plan6.StartCount != 2 {
		t.Fatalf("min-jobs plan = %+v, want raw=0 total=2 start=2", plan6)
	}

	// 向上取整：251/100 -> 3；3 个 Running 已在途 -> 只需补 0? desired3-inFlight3=0。
	plan7 := mustPlanJobs(t, scaling.JobQuotaInput{
		QueueDepth: 251, TargetLength: 100, MaxJobs: 50, Running: 1,
	})
	if plan7.RawDesired != 3 || plan7.StartCount != 2 {
		t.Fatalf("ceil+deduction plan = %+v, want raw=3 start=2 (3-1 running)", plan7)
	}
}

func TestPlanScaledJobs_InvalidInput(t *testing.T) {
	cases := []scaling.JobQuotaInput{
		{QueueDepth: 10, TargetLength: 0, MaxJobs: 5},
		{QueueDepth: 10, TargetLength: -1, MaxJobs: 5},
		{QueueDepth: 10, TargetLength: 2, MaxJobs: 0},
		{QueueDepth: 10, TargetLength: 2, MaxJobs: 5, MinJobs: 6},
		{QueueDepth: 10, TargetLength: 2, MaxJobs: 5, Running: -1},
		{QueueDepth: -1, TargetLength: 2, MaxJobs: 5},
	}
	for i, input := range cases {
		if _, err := scaling.PlanScaledJobs(input); !errors.Is(err, scaling.ErrInvalidJobQuota) {
			t.Fatalf("case #%d: expected ErrInvalidJobQuota, got %v", i, err)
		}
	}
}
