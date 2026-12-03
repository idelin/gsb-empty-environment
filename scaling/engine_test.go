package scaling_test

import (
	"context"
	"errors"
	"testing"
	"time"

	"prescreen.local/ps-233042baa9/scaling"
)

// TestEngineTick_EndToEnd 用脚本化 Scaler + 记录型 Applier 验证
// 采集 -> 裁决 -> 下发的完整节拍，覆盖 0 冷启动、冷却抑制与到期归零。
func TestEngineTick_EndToEnd(t *testing.T) {
	cfg := testConfig() // Cooldown=30s, Polling=10s, [0,20], ignore
	scaler := &scriptedScaler{
		name: "queue-depth",
		steps: []scaling.Result{
			{Sample: scaling.Sample{Name: "queue-depth", IsActive: true, Value: 20, TargetValue: 10}}, // ->2
			{Sample: scaling.Sample{Name: "queue-depth", IsActive: false, Value: 0, TargetValue: 10}}, // 冷却中
			{Sample: scaling.Sample{Name: "queue-depth", IsActive: false, Value: 0, TargetValue: 10}}, // 冷却到期
		},
	}
	var applied []int
	applier := scaling.ApplierFunc(func(_ context.Context, target int) error {
		applied = append(applied, target)
		return nil
	})
	engine, err := scaling.NewEngine(cfg, []scaling.Scaler{scaler}, applier)
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}

	ctx := context.Background()
	t0 := time.Unix(1_700_000_000, 0)

	d1, results, err := engine.Tick(ctx, t0, 0)
	if err != nil {
		t.Fatalf("tick1: %v", err)
	}
	if len(results) != 1 || results[0].Err != nil {
		t.Fatalf("tick1 poll results wrong: %+v", results)
	}
	if d1.Action != scaling.ActionActivate || d1.TargetReplicas != 2 {
		t.Fatalf("tick1 decision action=%s target=%d, want Activate/2", d1.Action, d1.TargetReplicas)
	}

	// 第二个节拍在 10s 后（一个 PollingInterval），副本已应用为 2；
	// 进入冷却窗，Min=0 无 Idle -> 保持 2。
	d2, _, err := engine.Tick(ctx, t0.Add(10*time.Second), 2)
	if err != nil {
		t.Fatalf("tick2: %v", err)
	}
	if d2.Action != scaling.ActionHold || d2.TargetReplicas != 2 || d2.CooldownElapsed {
		t.Fatalf("tick2 decision action=%s target=%d elapsed=%v, want Hold/2/false",
			d2.Action, d2.TargetReplicas, d2.CooldownElapsed)
	}

	// 第三个节拍到达冷却截止点（streak 起于 t0+10s，截止 t0+40s）。
	d3, _, err := engine.Tick(ctx, t0.Add(40*time.Second), 2)
	if err != nil {
		t.Fatalf("tick3: %v", err)
	}
	if d3.Action != scaling.ActionScaleDown || d3.TargetReplicas != 0 {
		t.Fatalf("tick3 decision action=%s target=%d, want ScaleDown/0", d3.Action, d3.TargetReplicas)
	}

	wantApplied := []int{2, 2, 0}
	if len(applied) != len(wantApplied) {
		t.Fatalf("applier calls = %v, want %v", applied, wantApplied)
	}
	for i := range wantApplied {
		if applied[i] != wantApplied[i] {
			t.Fatalf("applied[%d] = %d, want %d (full log %v)", i, applied[i], wantApplied[i], applied)
		}
	}

	if !engine.Gate().Due(t0) {
		t.Fatal("fresh poll gate should be due")
	}
}

func TestEngineTick_ApplierErrorPropagates(t *testing.T) {
	cfg := testConfig()
	scaler := &fakeScaler{name: "q", sample: scaling.Sample{Name: "q", IsActive: true, Value: 10, TargetValue: 10}}
	wantErr := errors.New("kube api unavailable")
	applier := scaling.ApplierFunc(func(context.Context, int) error { return wantErr })
	engine, err := scaling.NewEngine(cfg, []scaling.Scaler{scaler}, applier)
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	_, _, err = engine.Tick(context.Background(), time.Unix(0, 0), 0)
	if !errors.Is(err, wantErr) {
		t.Fatalf("Tick error = %v, want %v", err, wantErr)
	}
}
