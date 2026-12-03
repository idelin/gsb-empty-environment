package scaling_test

import (
	"errors"
	"testing"
	"time"

	"prescreen.local/ps-233042baa9/scaling"
)

func zeroInactiveResults() []scaling.Result {
	return []scaling.Result{
		{Sample: scaling.Sample{Name: "queue-depth", IsActive: false, Value: 0, TargetValue: 10}},
		{Sample: scaling.Sample{Name: "cpu-avg", IsActive: false, Value: 0, TargetValue: 1}},
	}
}

func activeQueueResults(value, target float64) []scaling.Result {
	return []scaling.Result{
		{Sample: scaling.Sample{Name: "queue-depth", IsActive: true, Value: value, TargetValue: target}},
	}
}

func TestZeroToOneActivation_ToIdleOrMinFloor(t *testing.T) {
	t0 := time.Unix(1_700_000_000, 0)

	// 配置 IdleReplicaCount=3、Min=1：冷启动先激活到温备基线 3（数值仅要求 1）。
	cfg := testConfig()
	cfg.MinReplicaCount = 1
	cfg.IdleReplicaCount = ptrInt(3)
	machine := mustNewMachine(t, cfg)
	dec := machine.Reconcile(scaling.ReconcileInput{
		Now: t0, CurrentReplicas: 0,
		Results: activeQueueResults(1, 10), // ceil(0.1)=1
	})
	if dec.Action != scaling.ActionActivate {
		t.Fatalf("action = %s, want Activate (reason: %s)", dec.Action, dec.Reason)
	}
	if dec.TargetReplicas != 3 {
		t.Fatalf("target = %d, want idle floor 3", dec.TargetReplicas)
	}

	// 未配置 Idle：回退到 MinReplicaCount=2。
	cfgMin := testConfig()
	cfgMin.MinReplicaCount = 2
	machineMin := mustNewMachine(t, cfgMin)
	decMin := machineMin.Reconcile(scaling.ReconcileInput{
		Now: t0, CurrentReplicas: 0,
		Results: activeQueueResults(1, 10),
	})
	if decMin.Action != scaling.ActionActivate || decMin.TargetReplicas != 2 {
		t.Fatalf("min-floor activation action=%s target=%d, want Activate/2", decMin.Action, decMin.TargetReplicas)
	}

	// Min=0 且无 Idle：Zero-to-One 至少拉起 1 副本。
	cfgZero := testConfig()
	machineZero := mustNewMachine(t, cfgZero)
	decZero := machineZero.Reconcile(scaling.ReconcileInput{
		Now: t0, CurrentReplicas: 0,
		Results: activeQueueResults(0, 10), // IsActive=true 但数值为 0
	})
	if decZero.TargetReplicas != 1 || decZero.Action != scaling.ActionActivate {
		t.Fatalf("zero-min activation target=%d action=%s, want 1/Activate", decZero.TargetReplicas, decZero.Action)
	}

	// 数值需求高于基线时取数值聚合结果。
	cfgBig := testConfig()
	cfgBig.IdleReplicaCount = ptrInt(2)
	machineBig := mustNewMachine(t, cfgBig)
	decBig := machineBig.Reconcile(scaling.ReconcileInput{
		Now: t0, CurrentReplicas: 0,
		Results: activeQueueResults(100, 10), // ceil=10
	})
	if decBig.TargetReplicas != 10 {
		t.Fatalf("numeric activation target = %d, want 10", decBig.TargetReplicas)
	}
}

// TestCooldownBoundaryAntiFlap 验证冷却窗边界：截止前一律抑制归零，
// 截止时刻（含等号）放行；中途的 Active 观测会重置连续 Inactive 段。
func TestCooldownBoundaryAntiFlap(t *testing.T) {
	t0 := time.Unix(1_700_000_000, 0)
	cfg := testConfig() // Cooldown=30s, Polling=10s, [0,20]

	t.Run("boundary inclusive", func(t *testing.T) {
		machine := mustNewMachine(t, cfg)
		activate := machine.Reconcile(scaling.ReconcileInput{
			Now: t0, CurrentReplicas: 0, Results: activeQueueResults(80, 10), // desired 8
		})
		if activate.Action != scaling.ActionActivate || activate.TargetReplicas != 8 {
			t.Fatalf("activation = %s/%d, want Activate/8", activate.Action, activate.TargetReplicas)
		}

		streakStart := t0.Add(10 * time.Second)
		firstInactive := machine.Reconcile(scaling.ReconcileInput{
			Now: streakStart, CurrentReplicas: 8, Results: zeroInactiveResults(),
		})
		wantDeadline := streakStart.Add(30 * time.Second)
		if !firstInactive.CooldownDeadline.Equal(wantDeadline) {
			t.Fatalf("deadline = %v, want %v", firstInactive.CooldownDeadline, wantDeadline)
		}
		if firstInactive.CooldownElapsed || firstInactive.ScaleToZeroAllowed {
			t.Fatal("cooldown must not be elapsed on first inactive poll")
		}
		if firstInactive.Action != scaling.ActionHold || firstInactive.TargetReplicas != 8 {
			t.Fatalf("first inactive decision action=%s target=%d, want Hold/8", firstInactive.Action, firstInactive.TargetReplicas)
		}

		// 截止点前 1ns：防抖抑制，绝不归零。
		before := machine.Reconcile(scaling.ReconcileInput{
			Now: wantDeadline.Add(-time.Nanosecond), CurrentReplicas: 8, Results: zeroInactiveResults(),
		})
		if before.CooldownElapsed || before.ScaleToZeroAllowed {
			t.Fatal("decision 1ns before deadline must keep zero gated")
		}
		if before.TargetReplicas != 8 || before.Action != scaling.ActionHold {
			t.Fatalf("pre-boundary decision target=%d action=%s, want Hold/8", before.TargetReplicas, before.Action)
		}

		// 恰好到达截止点：边界含等号，允许 Scale-to-Zero。
		atDeadline := machine.Reconcile(scaling.ReconcileInput{
			Now: wantDeadline, CurrentReplicas: 8, Results: zeroInactiveResults(),
		})
		if !atDeadline.CooldownElapsed || !atDeadline.ScaleToZeroAllowed {
			t.Fatal("decision at exact deadline must open scale-to-zero gate")
		}
		if atDeadline.TargetReplicas != 0 || atDeadline.Action != scaling.ActionScaleDown {
			t.Fatalf("deadline decision target=%d action=%s, want ScaleDown/0", atDeadline.TargetReplicas, atDeadline.Action)
		}
	})

	t.Run("active flap resets cooldown", func(t *testing.T) {
		machine := mustNewMachine(t, cfg)
		machine.Reconcile(scaling.ReconcileInput{Now: t0, CurrentReplicas: 0, Results: activeQueueResults(80, 10)})

		streakStart := t0
		machine.Reconcile(scaling.ReconcileInput{Now: streakStart, CurrentReplicas: 8, Results: zeroInactiveResults()})

		// 冷却窗中途出现一次 Active 抖动 -> 连续 Inactive 段被重置。
		flap := machine.Reconcile(scaling.ReconcileInput{
			Now: t0.Add(20 * time.Second), CurrentReplicas: 8, Results: activeQueueResults(80, 10),
		})
		if flap.Phase != scaling.PhaseActive {
			t.Fatalf("flap phase = %s, want Active", flap.Phase)
		}
		if since, polls := machine.InactiveStreak(); !since.IsZero() || polls != 0 {
			t.Fatalf("active flap must reset inactive streak, got since=%v polls=%d", since, polls)
		}

		// 新 Inactive 段从 t0+21s 的首轮观测开始，旧截止点 t0+30s 已过也不能归零。
		newStreak := t0.Add(21 * time.Second)
		machine.Reconcile(scaling.ReconcileInput{
			Now: newStreak, CurrentReplicas: 8, Results: zeroInactiveResults(),
		})
		afterFlap := machine.Reconcile(scaling.ReconcileInput{
			Now: t0.Add(30 * time.Second), CurrentReplicas: 8, Results: zeroInactiveResults(),
		})
		if !afterFlap.InactiveSince.Equal(newStreak) {
			t.Fatalf("new streak since = %v, want %v", afterFlap.InactiveSince, newStreak)
		}
		if afterFlap.CooldownElapsed {
			t.Fatal("old deadline passing must not count after an active flap")
		}
		if afterFlap.TargetReplicas != 8 {
			t.Fatalf("post-flap target = %d, want hold 8", afterFlap.TargetReplicas)
		}

		// 新窗口完整冷却后才放行。
		newDeadline := newStreak.Add(30 * time.Second)
		allowed := machine.Reconcile(scaling.ReconcileInput{
			Now: newDeadline, CurrentReplicas: 8, Results: zeroInactiveResults(),
		})
		if !allowed.ScaleToZeroAllowed || allowed.TargetReplicas != 0 {
			t.Fatalf("after full new cooldown allowed=%v target=%d, want allowed/0", allowed.ScaleToZeroAllowed, allowed.TargetReplicas)
		}
	})

	t.Run("drain to idle floor during cooldown", func(t *testing.T) {
		idleCfg := testConfig()
		idleCfg.IdleReplicaCount = ptrInt(2)
		machine := mustNewMachine(t, idleCfg)
		machine.Reconcile(scaling.ReconcileInput{Now: t0, CurrentReplicas: 0, Results: activeQueueResults(100, 10)}) // ->10

		inactiveAt := t0.Add(10 * time.Second)
		draining := machine.Reconcile(scaling.ReconcileInput{
			Now: inactiveAt, CurrentReplicas: 10, Results: zeroInactiveResults(),
		})
		// 冷却未过：缩到 Idle=2 保护基线，但不归零。
		if draining.TargetReplicas != 2 || draining.Action != scaling.ActionScaleDown {
			t.Fatalf("cooldown drain target=%d action=%s, want ScaleDown/2", draining.TargetReplicas, draining.Action)
		}

		deadline := inactiveAt.Add(30 * time.Second)
		toZero := machine.Reconcile(scaling.ReconcileInput{
			Now: deadline, CurrentReplicas: 2, Results: zeroInactiveResults(),
		})
		if toZero.TargetReplicas != 0 || toZero.Action != scaling.ActionScaleDown {
			t.Fatalf("post-cooldown target=%d action=%s, want ScaleDown/0", toZero.TargetReplicas, toZero.Action)
		}
	})
}

// TestMultiScalerHalfFailure 验证三路 Scaler 中一路持续采样失败时，
// ignore 策略下健康两路照常裁决、max 策略下错误兜底为上限且阻止归零。
func TestMultiScalerHalfFailure(t *testing.T) {
	t0 := time.Unix(1_700_000_100, 0)
	halfFailedActive := []scaling.Result{
		{Sample: scaling.Sample{Name: "queue-depth", IsActive: true, Value: 80, TargetValue: 10}},
		{Sample: scaling.Sample{Name: "timeseries-avg", IsActive: false, Value: 0, TargetValue: 1}},
		{Sample: scaling.Sample{Name: "missing-sampler"}, Err: errors.New("metric sample missing: deadline exceeded")},
	}
	halfFailedInactive := []scaling.Result{
		{Sample: scaling.Sample{Name: "queue-depth", IsActive: false, Value: 0, TargetValue: 10}},
		{Sample: scaling.Sample{Name: "timeseries-avg", IsActive: false, Value: 0, TargetValue: 1}},
		{Sample: scaling.Sample{Name: "missing-sampler"}, Err: errors.New("metric sample missing: deadline exceeded")},
	}

	cfg := testConfig() // Fallback=ignore, Cooldown=30s
	machine := mustNewMachine(t, cfg)

	first := machine.Reconcile(scaling.ReconcileInput{Now: t0, CurrentReplicas: 0, Results: halfFailedActive})
	if first.Phase != scaling.PhaseActive || !first.Aggregation.Active {
		t.Fatalf("half-failed active phase=%s, want Active", first.Phase)
	}
	if first.Aggregation.DesiredRaw != 8 {
		t.Fatalf("desired=%d, want queue ceil 8 (error scaler ignored)", first.Aggregation.DesiredRaw)
	}
	if first.Aggregation.ErrorCount != 1 || first.Aggregation.IgnoredErrors != 1 {
		t.Fatalf("error=%d ignored=%d, want 1/1", first.Aggregation.ErrorCount, first.Aggregation.IgnoredErrors)
	}
	if first.Action != scaling.ActionActivate || first.TargetReplicas != 8 {
		t.Fatalf("activation action=%s target=%d, want Activate/8", first.Action, first.TargetReplicas)
	}

	// 半失效持续：健康两路全部 Inactive，错误路仍被 ignore，冷却窗内保持 8。
	secondAt := t0.Add(10 * time.Second)
	second := machine.Reconcile(scaling.ReconcileInput{Now: secondAt, CurrentReplicas: 8, Results: halfFailedInactive})
	if second.Phase != scaling.PhaseInactive {
		t.Fatalf("phase=%s, want Inactive (ignored error must not flip phase)", second.Phase)
	}
	if second.Aggregation.IgnoredErrors != 1 {
		t.Fatalf("ignored errors=%d, want 1", second.Aggregation.IgnoredErrors)
	}
	if !second.CooldownDeadline.Equal(secondAt.Add(30 * time.Second)) {
		t.Fatalf("deadline=%v want %v", second.CooldownDeadline, secondAt.Add(30*time.Second))
	}
	if second.TargetReplicas != 8 || second.Action != scaling.ActionHold {
		t.Fatalf("cooldown hold target=%d action=%s, want Hold/8", second.TargetReplicas, second.Action)
	}

	deadline := secondAt.Add(30 * time.Second)
	afterCooldown := machine.Reconcile(scaling.ReconcileInput{Now: deadline, CurrentReplicas: 8, Results: halfFailedInactive})
	if !afterCooldown.ScaleToZeroAllowed || afterCooldown.TargetReplicas != 0 {
		t.Fatalf("after cooldown allowed=%v target=%d, want allowed/0", afterCooldown.ScaleToZeroAllowed, afterCooldown.TargetReplicas)
	}

	// max 回退：同一半失效输入，错误 Scaler 兜底 Max=20，持续 Active。
	maxCfg := testConfig()
	maxCfg.Fallback = scaling.FallbackMax
	maxMachine := mustNewMachine(t, maxCfg)
	maxFirst := maxMachine.Reconcile(scaling.ReconcileInput{Now: t0, CurrentReplicas: 0, Results: halfFailedInactive})
	if maxFirst.Phase != scaling.PhaseActive || maxFirst.Aggregation.DesiredRaw != 20 {
		t.Fatalf("max fallback phase=%s desired=%d, want Active/20", maxFirst.Phase, maxFirst.Aggregation.DesiredRaw)
	}
	if maxFirst.Action != scaling.ActionActivate || maxFirst.TargetReplicas != 20 {
		t.Fatalf("max activation action=%s target=%d, want Activate/20", maxFirst.Action, maxFirst.TargetReplicas)
	}
	maxLater := maxMachine.Reconcile(scaling.ReconcileInput{
		Now: deadline.Add(time.Hour), CurrentReplicas: 20, Results: halfFailedInactive,
	})
	if maxLater.Phase != scaling.PhaseActive || maxLater.TargetReplicas != 20 {
		t.Fatalf("persistent max fallback phase=%s target=%d, want Active/20", maxLater.Phase, maxLater.TargetReplicas)
	}
}

func TestScaleDownStepClamp(t *testing.T) {
	cfg := scaling.Config{
		MinReplicaCount:  0,
		MaxReplicaCount:  10,
		PollingInterval:  time.Second,
		CooldownPeriod:   0, // 测试步幅：冷却门立即开放
		MaxScaleDownStep: 3,
		Fallback:         scaling.FallbackIgnore,
	}
	machine := mustNewMachine(t, cfg)

	current := 10
	wantSequence := []struct {
		target int
		step   int
	}{
		{7, 3}, {4, 3}, {1, 3}, {0, 1},
	}
	for i, want := range wantSequence {
		dec := machine.Reconcile(scaling.ReconcileInput{
			Now: time.Unix(int64(i), 0), CurrentReplicas: current, Results: zeroInactiveResults(),
		})
		if dec.TargetReplicas != want.target {
			t.Fatalf("round %d: target=%d, want %d (reason=%s)", i, dec.TargetReplicas, want.target, dec.Reason)
		}
		if dec.AppliedDownStep != want.step {
			t.Fatalf("round %d: applied step=%d, want %d", i, dec.AppliedDownStep, want.step)
		}
		if dec.Action != scaling.ActionScaleDown {
			t.Fatalf("round %d: action=%s, want ScaleDown", i, dec.Action)
		}
		current = dec.TargetReplicas
	}
}

func TestScaleDownRateLimitTokenBucket(t *testing.T) {
	cfg := scaling.Config{
		MinReplicaCount:  0,
		MaxReplicaCount:  10,
		PollingInterval:  time.Second,
		CooldownPeriod:   0,
		MaxScaleDownStep: 2,
		ScaleDownRate:    1.0, // 每秒 1 副本；桶突发容量 = step = 2
		Fallback:         scaling.FallbackIgnore,
	}
	machine := mustNewMachine(t, cfg)
	origin := time.Unix(0, 0)
	results := zeroInactiveResults()

	// 首轮：突发令牌 2，步幅钳位 2 -> 10 -> 8，令牌耗尽。
	d1 := machine.Reconcile(scaling.ReconcileInput{Now: origin, CurrentReplicas: 10, Results: results})
	if d1.TargetReplicas != 8 || d1.AppliedDownStep != 2 {
		t.Fatalf("burst round target=%d step=%d, want 8/2", d1.TargetReplicas, d1.AppliedDownStep)
	}

	// 同一时刻重复裁决：无时间回填，速率预算为 0 -> 保持 8（不缩）。
	d2 := machine.Reconcile(scaling.ReconcileInput{Now: origin, CurrentReplicas: 8, Results: results})
	if d2.TargetReplicas != 8 || d2.Action != scaling.ActionHold || d2.AppliedDownStep != 0 {
		t.Fatalf("same-tick rate limited decision target=%d action=%s step=%d, want 8/Hold/0",
			d2.TargetReplicas, d2.Action, d2.AppliedDownStep)
	}

	// 经过 1s 回填 1 个令牌：步幅允许 2 但速率预算只给 1 -> 8 -> 7。
	d3 := machine.Reconcile(scaling.ReconcileInput{Now: origin.Add(time.Second), CurrentReplicas: 8, Results: results})
	if d3.TargetReplicas != 7 || d3.AppliedDownStep != 1 {
		t.Fatalf("refill round target=%d step=%d, want 7/1", d3.TargetReplicas, d3.AppliedDownStep)
	}

	// 再经过 1s：继续按 1 副本/秒下降 -> 6。
	d4 := machine.Reconcile(scaling.ReconcileInput{Now: origin.Add(2 * time.Second), CurrentReplicas: 7, Results: results})
	if d4.TargetReplicas != 6 || d4.AppliedDownStep != 1 {
		t.Fatalf("sustained round target=%d step=%d, want 6/1", d4.TargetReplicas, d4.AppliedDownStep)
	}
}

func TestInactivePhaseResidualMetricAndUnknownHold(t *testing.T) {
	cfg := testConfig()
	cfg.CooldownPeriod = 300 * time.Second
	machine := mustNewMachine(t, cfg)
	t0 := time.Unix(1_700_000_000, 0)

	// IsActive=false 但时序均值仍对应 4 个副本：数值通道独立驱动缩到 4。
	residual := []scaling.Result{
		{Sample: scaling.Sample{Name: "cpu-avg", IsActive: false, Value: 100, TargetValue: 30}},
	}
	dec := machine.Reconcile(scaling.ReconcileInput{Now: t0, CurrentReplicas: 10, Results: residual})
	if dec.Phase != scaling.PhaseInactive || dec.TargetReplicas != 4 || dec.Action != scaling.ActionScaleDown {
		t.Fatalf("residual metric decision phase=%s target=%d action=%s, want Inactive/4/ScaleDown",
			dec.Phase, dec.TargetReplicas, dec.Action)
	}

	// 全部采样失败且 ignore：Unknown 相位保持当前副本。
	allErrors := []scaling.Result{
		{Sample: scaling.Sample{Name: "a"}, Err: errors.New("timeout")},
		{Sample: scaling.Sample{Name: "b"}, Err: errors.New("timeout")},
	}
	hold := machine.Reconcile(scaling.ReconcileInput{Now: t0.Add(time.Second), CurrentReplicas: 4, Results: allErrors})
	if hold.Phase != scaling.PhaseUnknown || hold.TargetReplicas != 4 || hold.Action != scaling.ActionHold {
		t.Fatalf("unknown hold decision phase=%s target=%d action=%s, want Unknown/4/Hold",
			hold.Phase, hold.TargetReplicas, hold.Action)
	}
}

func TestPollGateCadence(t *testing.T) {
	gate := scaling.NewPollGate(10 * time.Second)
	t0 := time.Unix(0, 0)
	if !gate.Due(t0) {
		t.Fatal("first poll should be due")
	}
	if gate.Due(t0.Add(9*time.Second + 999*time.Millisecond)) {
		t.Fatal("poll within PollingInterval must be suppressed")
	}
	if !gate.Due(t0.Add(10 * time.Second)) {
		t.Fatal("poll exactly at PollingInterval boundary should be due")
	}
	if gate.Due(t0.Add(15 * time.Second)) {
		t.Fatal("5s after last accepted tick must still be suppressed")
	}
	if !gate.Due(t0.Add(20 * time.Second)) {
		t.Fatal("next interval boundary should be due")
	}
}

func TestNewMachineRejectsInvalidConfig(t *testing.T) {
	bad := []scaling.Config{
		{MaxReplicaCount: 0},
		{MaxReplicaCount: 10, MinReplicaCount: 11},
		{MaxReplicaCount: 10, IdleReplicaCount: ptrInt(11)},
		{MaxReplicaCount: 10, CooldownPeriod: -time.Second},
		{MaxReplicaCount: 10, Fallback: scaling.FallbackPolicy("bogus")},
		{MaxReplicaCount: 10, ScaleDownRate: -1},
		{MaxReplicaCount: 10, MaxScaleDownStep: -1},
	}
	for i, cfg := range bad {
		if _, err := scaling.NewMachine(cfg); err == nil {
			t.Fatalf("bad config #%d should be rejected: %+v", i, cfg)
		}
	}
}
