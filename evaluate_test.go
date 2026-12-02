package taint

import (
	"testing"
	"time"
)

func seconds(value int64) *int64 {
	return &value
}

func TestTolerationMatchingRules(t *testing.T) {
	gpuTaint := Taint{Key: "dedicated", Value: "gpu", Effect: EffectNoSchedule}
	emptyTaint := Taint{Effect: EffectNoExecute}

	tests := []struct {
		name       string
		toleration Toleration
		taint      Taint
		want       bool
	}{
		{
			name:       "equal matches key value and effect",
			toleration: Toleration{Key: "dedicated", Operator: TolerationOpEqual, Value: "gpu", Effect: EffectNoSchedule},
			taint:      gpuTaint,
			want:       true,
		},
		{
			name:       "equal rejects wrong value",
			toleration: Toleration{Key: "dedicated", Operator: TolerationOpEqual, Value: "cpu", Effect: EffectNoSchedule},
			taint:      gpuTaint,
			want:       false,
		},
		{
			name:       "empty operator defaults to equal",
			toleration: Toleration{Key: "dedicated", Value: "gpu", Effect: EffectNoSchedule},
			taint:      gpuTaint,
			want:       true,
		},
		{
			name:       "empty effect matches every effect",
			toleration: Toleration{Key: "dedicated", Operator: TolerationOpEqual, Value: "gpu"},
			taint:      gpuTaint,
			want:       true,
		},
		{
			name:       "effect mismatch is rejected",
			toleration: Toleration{Key: "dedicated", Operator: TolerationOpEqual, Value: "gpu", Effect: EffectNoExecute},
			taint:      gpuTaint,
			want:       false,
		},
		{
			name:       "exists ignores value",
			toleration: Toleration{Key: "dedicated", Operator: TolerationOpExists, Value: "cpu", Effect: EffectNoSchedule},
			taint:      gpuTaint,
			want:       true,
		},
		{
			name:       "exists rejects a different key",
			toleration: Toleration{Key: "zone", Operator: TolerationOpExists, Effect: EffectNoSchedule},
			taint:      gpuTaint,
			want:       false,
		},
		{
			name:       "empty key exists matches every key",
			toleration: Toleration{Operator: TolerationOpExists},
			taint:      gpuTaint,
			want:       true,
		},
		{
			name:       "empty key exists matches empty taint key",
			toleration: Toleration{Operator: TolerationOpExists, Effect: EffectNoExecute},
			taint:      emptyTaint,
			want:       true,
		},
		{
			name:       "equal empty key only matches empty key",
			toleration: Toleration{Key: "", Operator: TolerationOpEqual, Effect: EffectNoSchedule},
			taint:      gpuTaint,
			want:       false,
		},
		{
			name:       "equal empty key matches empty key",
			toleration: Toleration{Key: "", Operator: TolerationOpEqual, Effect: EffectNoExecute},
			taint:      emptyTaint,
			want:       true,
		},
		{
			name:       "unknown operator never matches",
			toleration: Toleration{Key: "dedicated", Operator: "Bogus", Value: "gpu"},
			taint:      gpuTaint,
			want:       false,
		},
	}

	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			if got := test.toleration.Tolerates(test.taint); got != test.want {
				t.Fatalf("Tolerates() = %v, want %v", got, test.want)
			}
		})
	}
}

func TestEffectDecisionsAreIndependent(t *testing.T) {
	taints := []Taint{
		{Key: "hard", Value: "gpu", Effect: EffectNoSchedule},
		{Key: "soft-a", Effect: EffectPreferNoSchedule},
		{Key: "soft-b", Effect: EffectPreferNoSchedule},
		{Key: "evict", Effect: EffectNoExecute},
	}
	tolerations := []Toleration{
		{Key: "hard", Operator: TolerationOpEqual, Value: "gpu", Effect: EffectNoSchedule},
		{Key: "soft-a", Operator: TolerationOpExists, Effect: EffectPreferNoSchedule},
	}

	hard := EvaluateNoSchedule(tolerations, taints)
	if !hard.Allowed || len(hard.Violations) != 0 {
		t.Fatalf("NoSchedule = %#v, want allowed", hard)
	}

	soft := EvaluatePreferNoSchedule(tolerations, taints)
	if len(soft.Violations) != 1 || soft.Violations[0].Key != "soft-b" {
		t.Fatalf("PreferNoSchedule violations = %#v", soft.Violations)
	}
	if soft.Penalty != DefaultPreferNoSchedulePenalty {
		t.Fatalf("PreferNoSchedule penalty = %d, want %d", soft.Penalty, DefaultPreferNoSchedulePenalty)
	}
	if got := EvaluatePreferNoScheduleWithPenalty(tolerations, taints, 7).Penalty; got != 7 {
		t.Fatalf("custom penalty = %d, want 7", got)
	}

	result := EvaluateNoExecute(tolerations, taints, time.Unix(0, 0))
	if result.Action != NoExecuteEvictNow || result.Reason != ReasonUntoleratedNoExecute {
		t.Fatalf("NoExecute = %#v, want immediate untolerated eviction", result)
	}
}

func TestNoExecuteMultipleTaintsUseEarliestDeadline(t *testing.T) {
	base := time.Unix(1_000, 0)
	taints := []Taint{
		{Key: "a", Effect: EffectNoExecute, TimeAdded: timePointer(base)},
		{Key: "b", Effect: EffectNoExecute, TimeAdded: timePointer(base.Add(2 * time.Second))},
	}
	tolerations := []Toleration{
		{Key: "a", Operator: TolerationOpExists, Effect: EffectNoExecute, TolerationSeconds: seconds(10)},
		{Key: "b", Operator: TolerationOpExists, Effect: EffectNoExecute, TolerationSeconds: seconds(5)},
	}

	result := EvaluateNoExecute(tolerations, taints, base)
	if result.Action != NoExecuteSchedule {
		t.Fatalf("action = %v, want schedule", result.Action)
	}
	wantDeadline := base.Add(7 * time.Second)
	if !result.Deadline.Equal(wantDeadline) {
		t.Fatalf("deadline = %v, want %v", result.Deadline, wantDeadline)
	}
	if result.Remaining != 7*time.Second {
		t.Fatalf("remaining = %v, want 7s", result.Remaining)
	}
}

func TestNoExecuteUsesMinimumMatchingGrace(t *testing.T) {
	base := time.Unix(2_000, 0)
	taints := []Taint{{Key: "spot", Value: "v", Effect: EffectNoExecute, TimeAdded: timePointer(base)}}
	tolerations := []Toleration{
		{Key: "spot", Operator: TolerationOpEqual, Value: "v", Effect: EffectNoExecute, TolerationSeconds: seconds(30)},
		{Key: "spot", Operator: TolerationOpEqual, Value: "v", Effect: EffectNoExecute, TolerationSeconds: seconds(8)},
		{Key: "spot", Operator: TolerationOpEqual, Value: "v", Effect: EffectNoExecute, TolerationSeconds: seconds(20)},
	}

	result := EvaluateNoExecute(tolerations, taints, base)
	if result.Action != NoExecuteSchedule || result.Remaining != 8*time.Second {
		t.Fatalf("result = %#v, want 8s schedule", result)
	}
}

func TestNoExecuteUnlimitedTolerationWins(t *testing.T) {
	base := time.Unix(3_000, 0)
	taints := []Taint{{Key: "spot", Effect: EffectNoExecute, TimeAdded: timePointer(base)}}
	tolerations := []Toleration{
		{Key: "spot", Operator: TolerationOpExists, Effect: EffectNoExecute, TolerationSeconds: seconds(1)},
		{Key: "spot", Operator: TolerationOpExists, Effect: EffectNoExecute},
	}

	result := EvaluateNoExecute(tolerations, taints, base)
	if result.Action != NoExecuteNone {
		t.Fatalf("result = %#v, want unlimited toleration", result)
	}
}

func TestNoExecuteUntoleratedWinsOverFiniteGrace(t *testing.T) {
	base := time.Unix(4_000, 0)
	taints := []Taint{
		{Key: "known", Effect: EffectNoExecute, TimeAdded: timePointer(base)},
		{Key: "unknown", Effect: EffectNoExecute, TimeAdded: timePointer(base)},
	}
	tolerations := []Toleration{
		{Key: "known", Operator: TolerationOpExists, Effect: EffectNoExecute, TolerationSeconds: seconds(60)},
	}

	result := EvaluateNoExecute(tolerations, taints, base)
	if result.Action != NoExecuteEvictNow || result.Reason != ReasonUntoleratedNoExecute {
		t.Fatalf("result = %#v, want immediate eviction", result)
	}
	if len(result.Violations) != 1 || result.Violations[0].Key != "unknown" {
		t.Fatalf("violations = %#v, want unknown taint", result.Violations)
	}
}

func TestNoExecuteExpiredFiniteGraceEvictsImmediately(t *testing.T) {
	base := time.Unix(5_000, 0)
	taints := []Taint{{Key: "spot", Effect: EffectNoExecute, TimeAdded: timePointer(base.Add(-10 * time.Second))}}
	tolerations := []Toleration{
		{Key: "spot", Operator: TolerationOpExists, Effect: EffectNoExecute, TolerationSeconds: seconds(5)},
	}

	result := EvaluateNoExecute(tolerations, taints, base)
	if result.Action != NoExecuteEvictNow || result.Reason != ReasonGracePeriodElapsed {
		t.Fatalf("result = %#v, want expired grace eviction", result)
	}
}

func TestNoExecuteZeroGraceEvictsImmediately(t *testing.T) {
	base := time.Unix(6_000, 0)
	taints := []Taint{{Key: "spot", Effect: EffectNoExecute, TimeAdded: timePointer(base.Add(time.Hour))}}
	tolerations := []Toleration{
		{Key: "spot", Operator: TolerationOpExists, Effect: EffectNoExecute, TolerationSeconds: seconds(0)},
	}

	result := EvaluateNoExecute(tolerations, taints, base)
	if result.Action != NoExecuteEvictNow {
		t.Fatalf("result = %#v, want immediate zero-grace eviction", result)
	}
}

func timePointer(value time.Time) *time.Time {
	return &value
}
