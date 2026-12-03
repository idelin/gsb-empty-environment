package scaling_test

import (
	"context"
	"testing"
	"time"

	"prescreen.local/ps-233042baa9/scaling"
)

func ptrInt(value int) *int { return &value }

func mustNewMachine(t *testing.T, cfg scaling.Config) *scaling.Machine {
	t.Helper()
	machine, err := scaling.NewMachine(cfg)
	if err != nil {
		t.Fatalf("scaling.NewMachine failed: %v", err)
	}
	return machine
}

// testConfig 返回冷却边界测试用的确定性配置：10s 轮询、30s 冷却、[0,20]。
func testConfig() scaling.Config {
	cfg := scaling.DefaultConfig()
	cfg.MinReplicaCount = 0
	cfg.MaxReplicaCount = 20
	cfg.PollingInterval = 10 * time.Second
	cfg.CooldownPeriod = 30 * time.Second
	cfg.Fallback = scaling.FallbackIgnore
	return cfg
}

// fakeScaler 是返回固定脚本的 Scaler。
type fakeScaler struct {
	name    string
	sample  scaling.Sample
	err     error
	panicOn bool
}

func (f *fakeScaler) Name() string { return f.name }

func (f *fakeScaler) Poll(_ context.Context) (scaling.Sample, error) {
	if f.panicOn {
		panic("fake scaler boom")
	}
	return f.sample, f.err
}

// scriptedScaler 每次 Poll 按脚本依次返回 Result，脚本耗尽后持续返回最后一条。
type scriptedScaler struct {
	name  string
	steps []scaling.Result
	call  int
}

func (s *scriptedScaler) Name() string { return s.name }

func (s *scriptedScaler) Poll(_ context.Context) (scaling.Sample, error) {
	index := s.call
	s.call++
	if index >= len(s.steps) {
		index = len(s.steps) - 1
	}
	result := s.steps[index]
	if result.Sample.Name == "" {
		result.Sample.Name = s.name
	}
	return result.Sample, result.Err
}

func mustPlanJobs(t *testing.T, input scaling.JobQuotaInput) scaling.JobPlan {
	t.Helper()
	plan, err := scaling.PlanScaledJobs(input)
	if err != nil {
		t.Fatalf("PlanScaledJobs unexpected error: %v", err)
	}
	return plan
}
