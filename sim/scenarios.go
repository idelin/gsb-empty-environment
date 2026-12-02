package sim

import (
	"fmt"
	"strings"

	"prescreen.local/ps-187ff48e74/statefulset"
)

func ptrInt(value int) *int { return &value }

func baseSpec(name string) statefulset.Spec {
	return statefulset.Spec{
		Name:     name,
		Replicas: 0,
		Policy:   statefulset.OrderedReady,
		Update: statefulset.UpdateStrategy{
			Mode:          statefulset.RollingUpdateMode,
			RollingUpdate: statefulset.RollingUpdateSpec{Partition: ptrInt(0)},
		},
		Retention: statefulset.PVCRetentionPolicy{
			WhenScaled:  statefulset.RetainPVC,
			WhenDeleted: statefulset.RetainPVC,
		},
		Template:        statefulset.Template{Image: name + ":v1", Version: "v1"},
		StuckAfterTicks: 3,
	}
}

func mustUpdate(driver *Driver, mutate func(*statefulset.Spec)) {
	if err := driver.R.UpdateSpec(mutate); err != nil {
		panic(err)
	}
}

func allReadyVersion(driver *Driver, replicas int, version string) bool {
	pods := driver.C.SnapshotPods()
	if len(pods) != replicas {
		return false
	}
	for _, pod := range pods {
		if pod.Deleting || !pod.Ready || pod.Revision != version {
			return false
		}
	}
	return true
}

func checkPVCOrdinals(checker *ScenarioChecker, driver *Driver, want []int, name string) {
	got := driver.C.PVCOrdinals()
	checker.Checkf(name, statefulset.IntsEqual(got, want), "want %v, got %v", want, got)
}

func checkCreateGate(checker *ScenarioChecker, driver *Driver) {
	violations := statefulset.CheckOrderedCreateGate(driver.ToTimeline())
	detail := ""
	if len(violations) > 0 {
		detail = "violations: " + strings.Join(violations.Strings(), "; ")
	}
	checker.Check("OrderedReady 创建就绪门禁全程成立", len(violations) == 0, detail)
}

func checkParallelCreateOrder(checker *ScenarioChecker, driver *Driver) {
	violations := statefulset.CheckParallelCreateOrder(driver.ToTimeline())
	detail := ""
	if len(violations) > 0 {
		detail = "violations: " + strings.Join(violations.Strings(), "; ")
	}
	checker.Check("Parallel 每个调度波次内 CreatePod 按序号升序", len(violations) == 0, detail)
}

func hasEvent(events []statefulset.Event, kind string) bool {
	for _, event := range events {
		if event.Kind == kind {
			return true
		}
	}
	return false
}

func crashEventCount(driver *Driver) int {
	count := 0
	for _, line := range driver.C.Events {
		if strings.Contains(line, "crash #") {
			count++
		}
	}
	return count
}

// RunScaleRetainScenario verifies multi-stage scale up/down with
// whenScaled=Retain: ascending creation with ready gates, descending single
// step deletion, PVC retention across scale-down and PVC reuse on scale-up.
func RunScaleRetainScenario() *Report {
	checker := NewChecker("S1 多阶段扩缩容 + whenScaled=Retain（顺序不变量与 PVC 复用）")
	driver := MustNewDriver(baseSpec("db-retain"))

	mustUpdate(driver, func(spec *statefulset.Spec) { spec.Replicas = 4 })
	if !driver.WaitReady(4, 120) {
		checker.Check("扩容 0→4 收敛", false, "timeout")
		return checker.Done(driver.Ticks)
	}
	checker.Check("扩容 0→4：4 个副本全部 Ready", allReadyVersion(driver, 4, "v1"), "")
	trace := driver.R.Trace()
	checker.Checkf("首轮 Pod 创建序号严格升序 [0 1 2 3]",
		statefulset.IntsEqual(statefulset.OrdinalsOf(trace, statefulset.ActionCreatePod, ""), []int{0, 1, 2, 3}),
		"got %v", statefulset.OrdinalsOf(trace, statefulset.ActionCreatePod, ""))
	checker.Checkf("首轮 PVC 创建序号 [0 1 2 3]",
		statefulset.IntsEqual(statefulset.OrdinalsOf(trace, statefulset.ActionCreatePVC, ""), []int{0, 1, 2, 3}),
		"got %v", statefulset.OrdinalsOf(trace, statefulset.ActionCreatePVC, ""))
	checkPVCOrdinals(checker, driver, []int{0, 1, 2, 3}, "4 个 PVC 初始全部绑定")
	checkCreateGate(checker, driver)

	cutoff := driver.Cutoff()
	mustUpdate(driver, func(spec *statefulset.Spec) { spec.Replicas = 2 })
	checker.Check("缩容 4→2：保留副本 Ready", driver.WaitReady(2, 120), "timeout")
	stage := driver.TraceSince(cutoff)
	checker.Checkf("缩容删除严格逆序单步 [3,2]",
		statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonScaleDown), []int{3, 2}),
		"got %v", statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonScaleDown))
	checkPVCOrdinals(checker, driver, []int{0, 1, 2, 3}, "whenScaled=Retain：缩容后 PVC-2/3 保留")
	checker.Checkf("缩容阶段不发起任何 DeletePVC",
		len(statefulset.OrdinalsOf(stage, statefulset.ActionDeletePVC, "")) == 0,
		"delete pvc ordinals %v", statefulset.OrdinalsOf(stage, statefulset.ActionDeletePVC, ""))

	cutoff = driver.Cutoff()
	mustUpdate(driver, func(spec *statefulset.Spec) { spec.Replicas = 5 })
	checker.Check("扩容 2→5：新副本 Ready", driver.WaitReady(5, 120), "timeout")
	stage = driver.TraceSince(cutoff)
	checker.Checkf("扩容 2→5 创建序号升序 [2,3,4]",
		statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionCreatePod, ""), []int{2, 3, 4}),
		"got %v", statefulset.OrdinalsOf(stage, statefulset.ActionCreatePod, ""))
	checker.Checkf("仅新建 PVC-4；PVC-2/3 被复用而非重建",
		statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionCreatePVC, ""), []int{4}),
		"got %v", statefulset.OrdinalsOf(stage, statefulset.ActionCreatePVC, ""))
	checker.Checkf("每个 PVC 生命周期内只 Create 一次",
		statefulset.IntsEqual(statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionCreatePVC, ""), []int{0, 1, 2, 3, 4}),
		"got %v", statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionCreatePVC, ""))
	checkPVCOrdinals(checker, driver, []int{0, 1, 2, 3, 4}, "扩容后 PVC 集合为 0..4")
	checkCreateGate(checker, driver)

	cutoff = driver.Cutoff()
	mustUpdate(driver, func(spec *statefulset.Spec) { spec.Replicas = 0 })
	checker.Check("缩容 5→0：所有副本终止", driver.WaitUntil(func() bool {
		return len(driver.C.SnapshotPods()) == 0
	}, 120), "timeout")
	stage = driver.TraceSince(cutoff)
	checker.Checkf("全量缩容删除顺序 [4,3,2,1,0]",
		statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonScaleDown), []int{4, 3, 2, 1, 0}),
		"got %v", statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonScaleDown))
	checkPVCOrdinals(checker, driver, []int{0, 1, 2, 3, 4}, "Replicas=0 时 Retain 策略下全部 PVC 仍保留")
	checker.Checkf("整个 Retain 运行零 DeletePVC",
		len(statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePVC, "")) == 0,
		"got %v", statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePVC, ""))
	checkCreateGate(checker, driver)
	return checker.Done(driver.Ticks)
}

// RunScaleDeletePVCScenario verifies whenScaled=Delete reclaims PVCs after
// the corresponding pod is fully gone, and that scale-up reprovisions them.
func RunScaleDeletePVCScenario() *Report {
	checker := NewChecker("S2 扩缩容 + whenScaled=Delete（PVC 回收与重新供给）")
	spec := baseSpec("db-delete")
	spec.Retention.WhenScaled = statefulset.DeletePVC
	driver := MustNewDriver(spec)

	mustUpdate(driver, func(s *statefulset.Spec) { s.Replicas = 3 })
	if !driver.WaitReady(3, 120) {
		checker.Check("初始扩容 0→3", false, "timeout")
		return checker.Done(driver.Ticks)
	}
	checkPVCOrdinals(checker, driver, []int{0, 1, 2}, "初始 PVC 0..2 存在")

	cutoff := driver.Cutoff()
	mustUpdate(driver, func(s *statefulset.Spec) { s.Replicas = 1 })
	checker.Check("缩容 3→1 收敛", driver.WaitReady(1, 120), "timeout")
	driver.Run(3) // flush delayed PVC GC
	stage := driver.TraceSince(cutoff)
	checker.Checkf("Pod 逆序删除 [2,1]",
		statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonScaleDown), []int{2, 1}),
		"got %v", statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonScaleDown))
	checker.Checkf("PVC 在 Pod 消失后按 whenScaled=Delete 回收 [2,1]",
		statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionDeletePVC, ""), []int{2, 1}),
		"got %v", statefulset.OrdinalsOf(stage, statefulset.ActionDeletePVC, ""))
	checkPVCOrdinals(checker, driver, []int{0}, "仅保留序号 0 的 PVC")

	cutoff = driver.Cutoff()
	mustUpdate(driver, func(s *statefulset.Spec) { s.Replicas = 2 })
	checker.Check("重新扩容 1→2 收敛", driver.WaitReady(2, 120), "timeout")
	stage = driver.TraceSince(cutoff)
	checker.Checkf("仅重建 Pod-1",
		statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionCreatePod, ""), []int{1}),
		"got %v", statefulset.OrdinalsOf(stage, statefulset.ActionCreatePod, ""))
	checker.Checkf("PVC-1 被重新供给（Delete 后再 Create）",
		statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionCreatePVC, ""), []int{1}),
		"got %v", statefulset.OrdinalsOf(stage, statefulset.ActionCreatePVC, ""))
	checkPVCOrdinals(checker, driver, []int{0, 1}, "PVC 集合恢复为 0..1")

	cutoff = driver.Cutoff()
	mustUpdate(driver, func(s *statefulset.Spec) { s.Replicas = 3 })
	checker.Check("再次扩容 2→3 收敛", driver.WaitReady(3, 120), "timeout")
	stage = driver.TraceSince(cutoff)
	checker.Checkf("重建 Pod-2 与 PVC-2",
		statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionCreatePod, ""), []int{2}) &&
			statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionCreatePVC, ""), []int{2}),
		"pods=%v pvcs=%v", statefulset.OrdinalsOf(stage, statefulset.ActionCreatePod, ""),
		statefulset.OrdinalsOf(stage, statefulset.ActionCreatePVC, ""))
	checkPVCOrdinals(checker, driver, []int{0, 1, 2}, "PVC 集合恢复为 0..2")
	checkCreateGate(checker, driver)
	return checker.Done(driver.Ticks)
}

// RunPartitionSlidingScenario verifies the RollingUpdate.Partition canary
// boundary while sliding the boundary both directions across two versions,
// with OrderedReady reverse one-by-one rebuilds.
func RunPartitionSlidingScenario() *Report {
	checker := NewChecker("S3 Partition 动态滑动 + 金丝雀边界（OrderedReady 逆序重建）")
	spec := baseSpec("web-canary")
	spec.Replicas = 4
	spec.Update.RollingUpdate.Partition = ptrInt(3)
	spec.Retention.WhenScaled = statefulset.DeletePVC // rollout must still never reclaim PVCs
	driver := MustNewDriver(spec)

	if !driver.WaitReady(4, 120) {
		checker.Check("初始 4 副本 v1 Ready", false, "timeout")
		return checker.Done(driver.Ticks)
	}
	checker.Check("初始边界 P=3：4 副本均为 v1", allReadyVersion(driver, 4, "v1"), "")

	runStage := func(label string, mutate func(*statefulset.Spec), partition int, newVersion, oldVersion string, wantDeletes []int) {
		cutoff := driver.Cutoff()
		mustUpdate(driver, mutate)
		converged := driver.WaitBoundary(partition, newVersion, oldVersion, 160)
		checker.Check(label+"：边界收敛", converged, "timeout")
		stage := driver.TraceSince(cutoff)
		got := statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonRollout)
		checker.Checkf(label+"：逆序重建删除序号符合预期", statefulset.IntsEqual(got, wantDeletes), "want %v got %v", wantDeletes, got)
		violations := statefulset.CheckRevisionBoundary(driver.C.SnapshotPods(), partition, newVersion, oldVersion)
		checker.Checkf(label+"：Partition 边界校验无违规", len(violations) == 0, strings.Join(violations.Strings(), "; "))
	}

	runStage("P=3 发布 v2（仅 3 号）", func(s *statefulset.Spec) {
		s.Template = statefulset.Template{Image: "web:v2", Version: "v2"}
	}, 3, "v2", "v1", []int{3})
	runStage("Partition 3→2（2 号进入金丝雀）", func(s *statefulset.Spec) {
		s.Update.RollingUpdate.Partition = ptrInt(2)
	}, 2, "v2", "v1", []int{2})
	runStage("Partition 2→1（1 号进入金丝雀）", func(s *statefulset.Spec) {
		s.Update.RollingUpdate.Partition = ptrInt(1)
	}, 1, "v2", "v1", []int{1})
	runStage("Partition 1→0（全量 v2）", func(s *statefulset.Spec) {
		s.Update.RollingUpdate.Partition = ptrInt(0)
	}, 0, "v2", "v1", []int{0})
	runStage("v3 + Partition 回滑到 2（新金丝雀 2,3）", func(s *statefulset.Spec) {
		s.Template = statefulset.Template{Image: "web:v3", Version: "v3"}
		s.Update.RollingUpdate.Partition = ptrInt(2)
	}, 2, "v3", "v2", []int{3, 2})
	runStage("Partition 2→1（1 号升 v3）", func(s *statefulset.Spec) {
		s.Update.RollingUpdate.Partition = ptrInt(1)
	}, 1, "v3", "v2", []int{1})
	runStage("Partition 1→0（0 号升 v3，全量完成）", func(s *statefulset.Spec) {
		s.Update.RollingUpdate.Partition = ptrInt(0)
	}, 0, "v3", "v2", []int{0})

	allRolloutDeletes := statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePod, statefulset.ReasonRollout)
	checker.Checkf("两轮滚动删除总序列 [3,2,1,0,3,2,1,0]",
		statefulset.IntsEqual(allRolloutDeletes, []int{3, 2, 1, 0, 3, 2, 1, 0}), "got %v", allRolloutDeletes)
	checker.Checkf("滚动更新全程不回收 PVC（即使 whenScaled=Delete）",
		len(statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePVC, "")) == 0,
		"got %v", statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePVC, ""))
	checkPVCOrdinals(checker, driver, []int{0, 1, 2, 3}, "4 个 PVC 全程稳定存在")
	checker.Check("最终全部副本为 v3 且 Ready", allReadyVersion(driver, 4, "v3"), "")
	checkCreateGate(checker, driver)
	return checker.Done(driver.Ticks)
}

// RunStrictRolloutGateScenario proves the OrderedReady rolling gate: with the
// default maxUnavailable=1, the next lower ordinal is not deleted until the
// higher rebuilt ordinal is observed Ready on the new revision, and no two
// rollout deletes happen in the same tick.
func RunStrictRolloutGateScenario() *Report {
	checker := NewChecker("S4 OrderedReady 滚动就绪门禁（逆序逐个重建）")
	spec := baseSpec("strict-gate")
	spec.Replicas = 3
	spec.Update.RollingUpdate.Partition = ptrInt(0)
	driver := MustNewDriver(spec)
	driver.C.ReadyDelay = 2

	if !driver.WaitReady(3, 120) {
		checker.Check("初始 v1 Ready", false, "timeout")
		return checker.Done(driver.Ticks)
	}
	cutoff := driver.Cutoff()
	mustUpdate(driver, func(s *statefulset.Spec) {
		s.Template = statefulset.Template{Image: "q:v2", Version: "v2"}
	})
	checker.Check("v1→v2 严格滚动收敛", driver.WaitBoundary(0, "v2", "", 180), "timeout")
	stage := driver.TraceSince(cutoff)
	checker.Checkf("滚动删除序列 [2,1,0]",
		statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonRollout), []int{2, 1, 0}),
		"got %v", statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonRollout))

	sameTickBursts := 0
	for _, tick := range driver.Ticks {
		count := 0
		for _, action := range tick.Actions {
			if action.Kind == statefulset.ActionDeletePod && action.Reason == statefulset.ReasonRollout {
				count++
			}
		}
		if count > 1 {
			sameTickBursts++
		}
	}
	checker.Checkf("每个 tick 至多一个滚动删除（单步）", sameTickBursts == 0, "bursts=%d", sameTickBursts)

	findRolloutDeleteTick := func(ordinal int) *TickRecord {
		for i := range driver.Ticks {
			for _, action := range driver.Ticks[i].Actions {
				if action.Kind == statefulset.ActionDeletePod &&
					action.Reason == statefulset.ReasonRollout && action.Ordinal == ordinal {
					return &driver.Ticks[i]
				}
			}
		}
		return nil
	}
	checkPredecessorReady := func(deletedOrdinal, higherOrdinal int) {
		record := findRolloutDeleteTick(deletedOrdinal)
		if record == nil {
			checker.Checkf("滚动删除就绪门禁（删除动作存在）", false,
				"未找到 DeletePod ordinal=%d", deletedOrdinal)
			return
		}
		for _, pod := range record.BeforePods {
			if pod.Ordinal == higherOrdinal {
				checker.Checkf(fmt.Sprintf("删除 %d 前高序号 %d 已 Ready 于 v2", deletedOrdinal, higherOrdinal),
					pod.Ready && !pod.Deleting && pod.Revision == "v2",
					"pod %d ready=%v deleting=%v revision=%q (tick %d)",
					higherOrdinal, pod.Ready, pod.Deleting, pod.Revision, record.Tick)
				return
			}
		}
		checker.Checkf("滚动删除前高序号邻居存在", false,
			"删除 %d 的 BeforePods 缺少 ordinal %d", deletedOrdinal, higherOrdinal)
	}
	checkPredecessorReady(1, 2)
	checkPredecessorReady(0, 1)
	checkCreateGate(checker, driver)
	return checker.Done(driver.Ticks)
}

// RunMaxUnavailableScenario verifies the maxUnavailable concurrency cap with
// Parallel policy: delete waves stay descending and the measured unavailable
// peak never exceeds the cap.
func RunMaxUnavailableScenario() *Report {
	checker := NewChecker("S5 Partition=0 + maxUnavailable=2（Parallel 并发上限）")
	spec := baseSpec("mu-parallel")
	spec.Replicas = 4
	spec.Policy = statefulset.Parallel
	spec.Update.RollingUpdate.Partition = ptrInt(0)
	spec.Update.RollingUpdate.MaxUnavailable = 2
	driver := MustNewDriver(spec)

	if !driver.WaitReady(4, 120) {
		checker.Check("初始 Ready", false, "timeout")
		return checker.Done(driver.Ticks)
	}
	stageStartTick := len(driver.Ticks)
	cutoff := driver.Cutoff()
	mustUpdate(driver, func(s *statefulset.Spec) {
		s.Template = statefulset.Template{Image: "m:v2", Version: "v2"}
	})
	checker.Check("并发滚动收敛", driver.WaitBoundary(0, "v2", "", 180), "timeout")
	stage := driver.TraceSince(cutoff)
	checker.Checkf("删除序号全局保持逆序 [3,2,1,0]",
		statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonRollout), []int{3, 2, 1, 0}),
		"got %v", statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonRollout))

	firstStageTick := driver.Ticks[stageStartTick]
	firstWave := statefulset.OrdinalsOf(firstStageTick.Actions, statefulset.ActionDeletePod, statefulset.ReasonRollout)
	checker.Checkf("首个调度波次并发删除 [3,2]（上限 2）",
		statefulset.IntsEqual(firstWave, []int{3, 2}), "first wave=%v", firstWave)
	peak := driver.MaxUnavailablePeak(stageStartTick, 4)
	checker.Checkf("不可用副本峰值 <= maxUnavailable=2", peak <= 2, "peak=%d", peak)
	checker.Checkf("并发上限确实被打满（峰值=2）", peak == 2, "peak=%d", peak)
	checkParallelCreateOrder(checker, driver)
	return checker.Done(driver.Ticks)
}

// RunOrderedMaxUnavailableScenario checks that an explicit cap also works on
// OrderedReady while the creation readiness gate still holds.
func RunOrderedMaxUnavailableScenario() *Report {
	checker := NewChecker("S6 OrderedReady + maxUnavailable=2（门禁不被并发破坏）")
	spec := baseSpec("mu-ordered")
	spec.Replicas = 3
	spec.Update.RollingUpdate.Partition = ptrInt(0)
	spec.Update.RollingUpdate.MaxUnavailable = 2
	driver := MustNewDriver(spec)

	if !driver.WaitReady(3, 120) {
		checker.Check("初始 Ready", false, "timeout")
		return checker.Done(driver.Ticks)
	}
	stageStartTick := len(driver.Ticks)
	cutoff := driver.Cutoff()
	mustUpdate(driver, func(s *statefulset.Spec) {
		s.Template = statefulset.Template{Image: "o:v2", Version: "v2"}
	})
	checker.Check("带并发上限的有序滚动收敛", driver.WaitBoundary(0, "v2", "", 180), "timeout")
	stage := driver.TraceSince(cutoff)
	checker.Checkf("删除序号仍为逆序 [2,1,0]",
		statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonRollout), []int{2, 1, 0}),
		"got %v", statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonRollout))
	peak := driver.MaxUnavailablePeak(stageStartTick, 3)
	checker.Checkf("不可用峰值 <= 2", peak <= 2, "peak=%d", peak)
	checkCreateGate(checker, driver)
	return checker.Done(driver.Ticks)
}

// RunParallelUnboundedScenario verifies the Parallel default (no explicit
// maxUnavailable): all outdated replicas are deleted in a single wave.
func RunParallelUnboundedScenario() *Report {
	checker := NewChecker("S7 Parallel 默认无并发上限（整波并行重建）")
	spec := baseSpec("parallel-all")
	spec.Replicas = 4
	spec.Policy = statefulset.Parallel
	spec.Update.RollingUpdate.Partition = ptrInt(0)
	driver := MustNewDriver(spec)

	if !driver.WaitReady(4, 120) {
		checker.Check("初始 Ready", false, "timeout")
		return checker.Done(driver.Ticks)
	}
	stageStartTick := len(driver.Ticks)
	cutoff := driver.Cutoff()
	mustUpdate(driver, func(s *statefulset.Spec) {
		s.Template = statefulset.Template{Image: "p:v2", Version: "v2"}
	})
	checker.Check("Parallel 滚动收敛", driver.WaitBoundary(0, "v2", "", 180), "timeout")
	stage := driver.TraceSince(cutoff)
	checker.Checkf("删除序列 [3,2,1,0]",
		statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonRollout), []int{3, 2, 1, 0}),
		"got %v", statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonRollout))
	firstWave := statefulset.OrdinalsOf(driver.Ticks[stageStartTick].Actions, statefulset.ActionDeletePod, statefulset.ReasonRollout)
	checker.Checkf("首个 tick 即并发删除全部 4 个副本",
		statefulset.IntsEqual(firstWave, []int{3, 2, 1, 0}), "first wave=%v", firstWave)
	peak := driver.MaxUnavailablePeak(stageStartTick, 4)
	checker.Checkf("并行峰值不可用=4（无上限）", peak == 4, "peak=%d", peak)
	checkParallelCreateOrder(checker, driver)
	return checker.Done(driver.Ticks)
}

// RunOnDeleteScenario verifies OnDelete mode: a template change does not
// trigger proactive deletes; only out-of-band replica failures cause
// recreation with the new template.
func RunOnDeleteScenario() *Report {
	checker := NewChecker("S8 OnDelete 更新模式 + 副本故障注入（KillPod 后按新模板重建）")
	spec := baseSpec("on-delete")
	spec.Replicas = 3
	spec.Update.Mode = statefulset.OnDeleteMode
	driver := MustNewDriver(spec)

	if !driver.WaitReady(3, 120) {
		checker.Check("初始 v1 Ready", false, "timeout")
		return checker.Done(driver.Ticks)
	}
	cutoff := driver.Cutoff()
	mustUpdate(driver, func(s *statefulset.Spec) {
		s.Template = statefulset.Template{Image: "od:v2", Version: "v2"}
	})
	driver.Run(8)
	stage := driver.TraceSince(cutoff)
	checker.Checkf("OnDelete：模板变更后无主动 DeletePod",
		len(statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, "")) == 0,
		"deletes=%v", statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, ""))
	checker.Check("OnDelete：3 个副本仍全部运行 v1", allReadyVersion(driver, 3, "v1"), "")

	driver.C.KillPod(2)
	checker.Check("故障注入 KillPod(2) 后以 v2 重建并 Ready", driver.WaitUntil(func() bool {
		version, ok := driver.C.RevisionAt(2)
		return ok && version == "v2" && driver.C.ReadyAt(2)
	}, 80), "timeout")
	lastCreate2 := ""
	for _, action := range driver.R.Trace() {
		if action.Kind == statefulset.ActionCreatePod && action.Ordinal == 2 {
			lastCreate2 = action.Revision
		}
	}
	checker.Checkf("重建 Pod-2 使用新模板 v2", lastCreate2 == "v2", "last create revision=%q", lastCreate2)

	driver.C.KillPod(0)
	checker.Check("故障注入 KillPod(0) 后以 v2 重建并 Ready", driver.WaitUntil(func() bool {
		version, ok := driver.C.RevisionAt(0)
		return ok && version == "v2" && driver.C.ReadyAt(0)
	}, 80), "timeout")

	versions := map[int]string{}
	for _, pod := range driver.C.SnapshotPods() {
		versions[pod.Ordinal] = pod.Revision
	}
	checker.Checkf("OnDelete 边界符合预期 {0:v2,1:v1,2:v2}",
		versions[0] == "v2" && versions[1] == "v1" && versions[2] == "v2", "versions=%v", versions)
	checker.Checkf("控制器全程未发起 DeletePod（故障为带外注入）",
		len(statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePod, "")) == 0,
		"deletes=%v", statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePod, ""))
	checkCreateGate(checker, driver)
	return checker.Done(driver.Ticks)
}

// RunRollbackCanaryScenario injects a never-Ready bad canary revision at
// Partition=2, verifies stuck detection and safe rollback to v1 with ordered
// rebuild and untouched PVCs.
func RunRollbackCanaryScenario() *Report {
	checker := NewChecker("S9 坏版本金丝雀卡住 → 安全回滚（P=2，PVC 不动）")
	spec := baseSpec("rollback-canary")
	spec.Replicas = 3
	spec.Update.RollingUpdate.Partition = ptrInt(2)
	spec.Retention.WhenScaled = statefulset.DeletePVC
	driver := MustNewDriver(spec)

	if !driver.WaitReady(3, 120) {
		checker.Check("初始 v1 Ready", false, "timeout")
		return checker.Done(driver.Ticks)
	}
	driver.C.SetFault(Fault{Ordinal: 2, Kind: FaultBadRevision, Version: "v2-bad"})
	mustUpdate(driver, func(s *statefulset.Spec) {
		s.Template = statefulset.Template{Image: "db:v2-bad", Version: "v2-bad"}
	})
	checker.Check("坏版本卡住被 Stuck 检测捕获", driver.WaitStuck(40),
		driver.R.Status().StuckReason)
	driver.Run(3)

	checker.Check("Stuck 原因非空", driver.R.Status().Stuck && driver.R.Status().StuckReason != "",
		driver.R.Status().StuckReason)
	checker.Checkf("卡住前仅重建 2 号（分区边界 + 串行门禁）",
		statefulset.IntsEqual(statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePod, statefulset.ReasonRollout), []int{2}),
		"got %v", statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePod, statefulset.ReasonRollout))
	versions := map[int]string{}
	for _, pod := range driver.C.SnapshotPods() {
		versions[pod.Ordinal] = pod.Revision
	}
	checker.Checkf("0/1 号保持 v1，2 号为坏版本且未 Ready",
		versions[0] == "v1" && versions[1] == "v1" && versions[2] == "v2-bad" && !driver.C.ReadyAt(2),
		"versions=%v ready2=%v", versions, driver.C.ReadyAt(2))
	checkPVCOrdinals(checker, driver, []int{0, 1, 2}, "故障期间 PVC 不受影响")
	checker.Checkf("故障/滚动期间无 DeletePVC",
		len(statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePVC, "")) == 0, "")

	rev, err := driver.R.RollbackPrevious(false)
	checker.Check("卡住状态下 RollbackPrevious(force=false) 被允许", err == nil, fmtErr(err))
	checker.Checkf("回滚以新修订号承载旧模板（revision 3 = v1, cause=rollback）",
		err == nil && rev.ID == 3 && rev.Version == "v1" && rev.Cause == "rollback",
		"rev=%+v err=%v", rev, err)
	checker.Check("回滚后状态标记 RollbackActive", driver.R.Status().RollbackActive, "")
	checker.Check("回滚重建全部恢复 v1 并 Ready",
		driver.WaitBoundary(0, "v1", "", 120), "timeout")
	checker.Checkf("回滚重建删除序号 [2]",
		statefulset.IntsEqual(statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePod, statefulset.ReasonRollback), []int{2}),
		"got %v", statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePod, statefulset.ReasonRollback))
	checker.Check("发出 RollbackCompleted 事件", hasEvent(driver.R.Events(), statefulset.EventRollbackCompleted), "")
	checker.Check("最终全部 v1 Ready", allReadyVersion(driver, 3, "v1"), "")
	checkPVCOrdinals(checker, driver, []int{0, 1, 2}, "回滚全程保留 PVC")
	checker.Checkf("回滚运行零 DeletePVC",
		len(statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePVC, "")) == 0, "")
	checkCreateGate(checker, driver)
	return checker.Done(driver.Ticks)
}

// RunRollbackGateBlockScenario injects a bad revision across the whole
// Partition=0 rollout and proves the serial readiness gate prevents any lower
// ordinal from being touched while the highest canary is stuck; rollback
// then restores the fleet.
func RunRollbackGateBlockScenario() *Report {
	checker := NewChecker("S10 坏版本卡住时门禁保护低序号（P=0 只动 2 号）→ 回滚恢复")
	spec := baseSpec("rollback-block")
	spec.Replicas = 3
	spec.Update.RollingUpdate.Partition = ptrInt(0)
	driver := MustNewDriver(spec)

	if !driver.WaitReady(3, 120) {
		checker.Check("初始 v1 Ready", false, "timeout")
		return checker.Done(driver.Ticks)
	}
	driver.C.SetFault(Fault{Ordinal: 2, Kind: FaultBadRevision, Version: "v2-bad"})
	mustUpdate(driver, func(s *statefulset.Spec) {
		s.Template = statefulset.Template{Image: "db:bad", Version: "v2-bad"}
	})
	checker.Check("坏版本卡住检测", driver.WaitStuck(40), driver.R.Status().StuckReason)
	driver.Run(4)

	checker.Checkf("串行门禁阻塞：滚动删除仅有 [2]，1/0 号未被删除",
		statefulset.IntsEqual(statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePod, statefulset.ReasonRollout), []int{2}),
		"got %v", statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePod, statefulset.ReasonRollout))
	checker.Checkf("低序号 0/1 仍 Ready 于 v1（法定人数安全）",
		driver.C.ReadyAt(0) && driver.C.ReadyAt(1) &&
			mustRevision(driver, 0) == "v1" && mustRevision(driver, 1) == "v1",
		"rev0=%q rev1=%q", mustRevision(driver, 0), mustRevision(driver, 1))

	_, err := driver.R.RollbackPrevious(false)
	checker.Check("安全回滚执行成功", err == nil, fmtErr(err))
	checker.Check("回滚后全量恢复 v1", driver.WaitBoundary(0, "v1", "", 120), "timeout")
	checker.Checkf("回滚删除序列 [2]",
		statefulset.IntsEqual(statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePod, statefulset.ReasonRollback), []int{2}),
		"got %v", statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePod, statefulset.ReasonRollback))
	checker.Check("最终 3 副本 v1 Ready", allReadyVersion(driver, 3, "v1"), "")
	checkCreateGate(checker, driver)
	return checker.Done(driver.Ticks)
}

// RunCrashLoopScenario injects periodic crashes on the rebuilt highest
// ordinal and verifies the ordered rollout still completes with correct order.
func RunCrashLoopScenario() *Report {
	checker := NewChecker("S11 副本 CrashLoop 故障注入下的有序滚动韧性")
	spec := baseSpec("crash-loop")
	spec.Replicas = 2
	spec.Update.RollingUpdate.Partition = ptrInt(0)
	driver := MustNewDriver(spec)

	if !driver.WaitReady(2, 120) {
		checker.Check("初始 Ready", false, "timeout")
		return checker.Done(driver.Ticks)
	}
	driver.C.SetFault(Fault{Ordinal: 1, Kind: FaultCrashLoop, CrashEvery: 1})
	cutoff := driver.Cutoff()
	mustUpdate(driver, func(s *statefulset.Spec) {
		s.Template = statefulset.Template{Image: "c:v2", Version: "v2"}
	})
	checker.Check("CrashLoop 下滚动最终收敛 v2", driver.WaitBoundary(0, "v2", "", 200), "timeout")
	driver.C.ClearFault(1)
	driver.Run(4)
	checker.Check("清除故障后两副本稳定 Ready", driver.WaitReady(2, 40), "timeout")
	stage := driver.TraceSince(cutoff)
	checker.Checkf("崩溃干扰下删除顺序仍为 [1,0]",
		statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonRollout), []int{1, 0}),
		"got %v", statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonRollout))
	checker.Checkf("仿真确实注入了崩溃事件（>=1）", crashEventCount(driver) >= 1, "crash events=%d", crashEventCount(driver))
	checker.Check("最终全部 v2 Ready", allReadyVersion(driver, 2, "v2"), "")
	checkCreateGate(checker, driver)
	return checker.Done(driver.Ticks)
}

// RunDeletionRetainScenario verifies whenDeleted=Retain keeps all PVCs after
// the StatefulSet is drained in descending order.
func RunDeletionRetainScenario() *Report {
	checker := NewChecker("S12 删除 StatefulSet + whenDeleted=Retain（PVC 保留）")
	spec := baseSpec("del-retain")
	spec.Replicas = 3
	spec.Retention.WhenDeleted = statefulset.RetainPVC
	driver := MustNewDriver(spec)

	if !driver.WaitReady(3, 120) {
		checker.Check("初始 Ready", false, "timeout")
		return checker.Done(driver.Ticks)
	}
	checkPVCOrdinals(checker, driver, []int{0, 1, 2}, "删除前 3 个 PVC 存在")
	cutoff := driver.Cutoff()
	driver.R.DeleteStatefulSet()
	checker.Check("STS 删除流程到达 DeletionComplete", driver.WaitUntil(func() bool {
		return driver.R.Status().DeletionComplete
	}, 160), "timeout")
	stage := driver.TraceSince(cutoff)
	checker.Checkf("删除副本逆序 [2,1,0]",
		statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonDeleteSTS), []int{2, 1, 0}),
		"got %v", statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonDeleteSTS))
	checker.Check("所有 Pod 已消失", len(driver.C.SnapshotPods()) == 0, "")
	checkPVCOrdinals(checker, driver, []int{0, 1, 2}, "whenDeleted=Retain：3 个 PVC 全部保留")
	checker.Checkf("无 DeletePVC 动作",
		len(statefulset.OrdinalsOf(stage, statefulset.ActionDeletePVC, "")) == 0, "")
	checker.Check("记录 whenDeleted=Retain 决策事件", hasEvent(driver.R.Events(), statefulset.EventPVCRetention), "")
	return checker.Done(driver.Ticks)
}

// RunDeletionDeleteScenario verifies whenDeleted=Delete reclaims every PVC
// after draining the StatefulSet.
func RunDeletionDeleteScenario() *Report {
	checker := NewChecker("S13 删除 StatefulSet + whenDeleted=Delete（PVC 全部回收）")
	spec := baseSpec("del-delete")
	spec.Replicas = 3
	spec.Retention.WhenDeleted = statefulset.DeletePVC
	driver := MustNewDriver(spec)

	if !driver.WaitReady(3, 120) {
		checker.Check("初始 Ready", false, "timeout")
		return checker.Done(driver.Ticks)
	}
	cutoff := driver.Cutoff()
	driver.R.DeleteStatefulSet()
	checker.Check("STS 删除 + PVC 回收到达 DeletionComplete", driver.WaitUntil(func() bool {
		return driver.R.Status().DeletionComplete
	}, 160), "timeout")
	stage := driver.TraceSince(cutoff)
	checker.Checkf("删除副本逆序 [2,1,0]",
		statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonDeleteSTS), []int{2, 1, 0}),
		"got %v", statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonDeleteSTS))
	checker.Checkf("PVC 按 whenDeleted=Delete 逆序回收 [2,1,0]",
		statefulset.IntsEqual(statefulset.OrdinalsOf(stage, statefulset.ActionDeletePVC, ""), []int{2, 1, 0}),
		"got %v", statefulset.OrdinalsOf(stage, statefulset.ActionDeletePVC, ""))
	checkPVCOrdinals(checker, driver, []int{}, "所有 PVC 已回收")
	checker.Check("记录 whenDeleted=Delete 决策事件", hasEvent(driver.R.Events(), statefulset.EventPVCRetention), "")
	return checker.Done(driver.Ticks)
}

// RunAllScenarios executes the full verification suite.
func RunAllScenarios() []*Report {
	return []*Report{
		RunScaleRetainScenario(),
		RunScaleDeletePVCScenario(),
		RunPartitionSlidingScenario(),
		RunStrictRolloutGateScenario(),
		RunMaxUnavailableScenario(),
		RunOrderedMaxUnavailableScenario(),
		RunParallelUnboundedScenario(),
		RunOnDeleteScenario(),
		RunRollbackCanaryScenario(),
		RunRollbackGateBlockScenario(),
		RunCrashLoopScenario(),
		RunDeletionRetainScenario(),
		RunDeletionDeleteScenario(),
		RunPartitionMaxUnavailableScenario(),
	}
}

// RunPartitionMaxUnavailableScenario verifies the headline combination of a
// non-zero Partition canary boundary with an explicit maxUnavailable
// concurrency cap: only ordinals >= Partition move, in descending waves, and
// the unavailable peak stays within the cap.
func RunPartitionMaxUnavailableScenario() *Report {
	checker := NewChecker("S14 Partition=2 金丝雀边界 + maxUnavailable=2 组合（N=5, Parallel）")
	spec := baseSpec("canary-mu")
	spec.Replicas = 5
	spec.Policy = statefulset.Parallel
	spec.Update.RollingUpdate.Partition = ptrInt(2)
	spec.Update.RollingUpdate.MaxUnavailable = 2
	driver := MustNewDriver(spec)

	if !driver.WaitReady(5, 120) {
		checker.Check("初始 5 副本 v1 Ready", false, "timeout")
		return checker.Done(driver.Ticks)
	}
	stageStartTick := len(driver.Ticks)
	cutoff := driver.Cutoff()
	mustUpdate(driver, func(s *statefulset.Spec) {
		s.Template = statefulset.Template{Image: "cm:v2", Version: "v2"}
	})
	checker.Check("P=2 + MU=2 组合滚动收敛到边界", driver.WaitBoundary(2, "v2", "v1", 180), "timeout")
	stage := driver.TraceSince(cutoff)
	deletes := statefulset.OrdinalsOf(stage, statefulset.ActionDeletePod, statefulset.ReasonRollout)
	checker.Checkf("仅金丝雀集合 {2,3,4} 被逆序重建，总序列 [4,3,2]",
		statefulset.IntsEqual(deletes, []int{4, 3, 2}), "got %v", deletes)
	allRolloutDeletes := statefulset.OrdinalsOf(driver.R.Trace(), statefulset.ActionDeletePod, statefulset.ReasonRollout)
	onlyCanary := statefulset.IntsEqual(allRolloutDeletes, []int{4, 3, 2})
	for _, ordinal := range allRolloutDeletes {
		if ordinal < 2 {
			onlyCanary = false
		}
	}
	checker.Checkf("低序号 0/1 从未被滚动删除（全部删除序号 ∈ {2,3,4}）", onlyCanary,
		"all rollout deletes=%v", allRolloutDeletes)
	violations := statefulset.CheckRevisionBoundary(driver.C.SnapshotPods(), 2, "v2", "v1")
	checker.Checkf("最终 Partition 边界精确（0,1=v1；2,3,4=v2）", len(violations) == 0,
		strings.Join(violations.Strings(), "; "))
	peak := driver.MaxUnavailablePeak(stageStartTick, 5)
	checker.Checkf("不可用峰值 <= maxUnavailable=2", peak <= 2, "peak=%d", peak)
	checker.Checkf("并发窗口被打满（peak=2）", peak == 2, "peak=%d", peak)
	checkPVCOrdinals(checker, driver, []int{0, 1, 2, 3, 4}, "滚动期间 5 个 PVC 稳定保留")
	checkParallelCreateOrder(checker, driver)
	return checker.Done(driver.Ticks)
}

func mustRevision(driver *Driver, ordinal int) string {
	version, ok := driver.C.RevisionAt(ordinal)
	if !ok {
		return "<absent>"
	}
	return version
}

func fmtErr(err error) string {
	if err == nil {
		return ""
	}
	return err.Error()
}
