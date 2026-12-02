package ssp_test

import (
	"context"
	"errors"
	"fmt"
	"math/rand"
	"sort"
	"strconv"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"prescreen.local/ps-ab02ff8c87/ssp"
)

// readOutcome 记录一次 Worker.Read 的返回（快照或错误）。
type readOutcome struct {
	step int64
	snap *ssp.Snapshot
	err  error
}

// errCollector 让多个压测 goroutine 并发收集断言失败。
type errCollector struct {
	mu     sync.Mutex
	issues []string
}

func (e *errCollector) addf(format string, args ...any) {
	e.mu.Lock()
	defer e.mu.Unlock()
	e.issues = append(e.issues, fmt.Sprintf(format, args...))
}

func (e *errCollector) assertClean(t *testing.T) {
	t.Helper()
	e.mu.Lock()
	defer e.mu.Unlock()
	for _, issue := range e.issues {
		t.Error(issue)
	}
}

func workerKey(worker string, clock int64) string {
	return worker + "@" + strconv.FormatInt(clock, 10)
}

func equalStringSlice(got, want []string) bool {
	if len(got) != len(want) {
		return false
	}
	for i := range got {
		if got[i] != want[i] {
			return false
		}
	}
	return true
}

// assertKeySet 断言快照可见更新标识集合与 want 完全一致（顺序无关）。
func assertKeySet(t *testing.T, got []string, want ...string) {
	t.Helper()
	gotSet := make(map[string]struct{}, len(got))
	for _, key := range got {
		gotSet[key] = struct{}{}
	}
	if len(gotSet) != len(got) {
		t.Fatalf("visible keys contain duplicates: %v", got)
	}
	wantSet := make(map[string]struct{}, len(want))
	for _, key := range want {
		wantSet[key] = struct{}{}
	}
	if len(gotSet) != len(wantSet) {
		t.Fatalf("visible key set = %v, want %v", sortedKeys(gotSet), sortedKeys(wantSet))
	}
	for key := range wantSet {
		if _, ok := gotSet[key]; !ok {
			t.Fatalf("visible key set = %v, missing %q", sortedKeys(gotSet), key)
		}
	}
}

func sortedKeys(set map[string]struct{}) []string {
	keys := make([]string, 0, len(set))
	for key := range set {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	return keys
}

// waitWaiters 轮询直到协调器上至少有 want 个阻塞 Read（测试同步用）。
func waitWaiters(t *testing.T, coord *ssp.Coordinator, want int, within time.Duration) {
	t.Helper()
	deadline := time.Now().Add(within)
	for time.Now().Before(deadline) {
		if coord.WaiterCount() >= want {
			return
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatalf("waiter count = %d, want >= %d after %s", coord.WaiterCount(), want, within)
}

func waitNoWaiters(t *testing.T, coord *ssp.Coordinator, within time.Duration) {
	t.Helper()
	deadline := time.Now().Add(within)
	for time.Now().Before(deadline) {
		if coord.WaiterCount() == 0 {
			return
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatalf("waiter count = %d, want 0 after %s", coord.WaiterCount(), within)
}

// collectOutcomes 从通道精确读取 n 个 Read 结果，超时即失败。
func collectOutcomes(t *testing.T, ch <-chan readOutcome, n int, within time.Duration) []readOutcome {
	t.Helper()
	timer := time.NewTimer(within)
	defer timer.Stop()
	outcomes := make([]readOutcome, 0, n)
	for len(outcomes) < n {
		select {
		case outcome := <-ch:
			outcomes = append(outcomes, outcome)
		case <-timer.C:
			t.Fatalf("collected %d/%d read outcomes within %s", len(outcomes), n, within)
		}
	}
	return outcomes
}

func mustRead(t *testing.T, worker *ssp.Worker, ctx context.Context, step int64) *ssp.Snapshot {
	t.Helper()
	snap, err := worker.Read(ctx, step)
	if err != nil {
		t.Fatalf("worker %s Read(%d): %v", worker.ID(), step, err)
	}
	return snap
}

func mustCommit(t *testing.T, worker *ssp.Worker, step int64, delta ...float64) {
	t.Helper()
	if err := worker.Commit(step, delta); err != nil {
		t.Fatalf("worker %s Commit(%d): %v", worker.ID(), step, err)
	}
}

func outcomeByStep(outcomes []readOutcome) map[int64]readOutcome {
	byStep := make(map[int64]readOutcome, len(outcomes))
	for _, outcome := range outcomes {
		byStep[outcome.step] = outcome
	}
	return byStep
}

// TestVersionVector 验证版本向量的合并、提升与相等语义。
func TestVersionVector(t *testing.T) {
	vv := ssp.NewVersionVector()
	vv.Set("a", 2)
	vv.Set("a", 5)
	vv.Set("b", 1)
	if got := vv.Get("a"); got != 5 {
		t.Fatalf("Get(a)=%d, want 5", got)
	}

	other := ssp.VersionVector{"a": 3, "c": 9}
	vv.Merge(other)
	if !vv.Equal(ssp.VersionVector{"a": 5, "b": 1, "c": 9}) {
		t.Fatalf("merged vector = %s", vv.String())
	}

	clone := vv.Clone()
	clone.Set("a", 100)
	if vv.Get("a") != 5 {
		t.Fatal("Clone must be a deep copy")
	}
	if !vv.Equal(ssp.VersionVector{"a": 5, "b": 1, "c": 9}) {
		t.Fatalf("original mutated through clone: %s", vv.String())
	}

	// 时钟步从 0 开始：水位恰为 0 的 Worker 也必须出现在向量中。
	zeroVector := ssp.NewVersionVector()
	zeroVector.Set("root", 0)
	if !zeroVector.Has("root") || zeroVector.Get("root") != 0 {
		t.Fatalf("Set(worker, 0) must record the worker: %s", zeroVector.String())
	}
	if !zeroVector.Equal(ssp.VersionVector{"root": 0}) {
		t.Fatalf("zero-clock vector = %s, want {root@0}", zeroVector.String())
	}
}

// TestStoreVisibilityCutoff 直接验证可见性边界公式 cutoff = c - s - 1、
// 版本向量汇总与按提交顺序的增量折叠。
func TestStoreVisibilityCutoff(t *testing.T) {
	store := ssp.NewVersionStore([]float64{0})
	updates := []ssp.Update{
		{Worker: "A", Clock: 0, Delta: []float64{1}},
		{Worker: "B", Clock: 0, Delta: []float64{10}},
		{Worker: "A", Clock: 1, Delta: []float64{1}},
		{Worker: "B", Clock: 1, Delta: []float64{10}},
		{Worker: "A", Clock: 2, Delta: []float64{1}},
		{Worker: "B", Clock: 2, Delta: []float64{10}},
		{Worker: "A", Clock: 3, Delta: []float64{1}},
	}
	for _, update := range updates {
		if _, err := store.Append(update); err != nil {
			t.Fatalf("Append %s@%d: %v", update.Worker, update.Clock, err)
		}
	}

	// 读者 A，c=4，s=2 -> cutoff=1：
	// 全局 <=1 的 A0,B0,A1,B1 全部可见；A 自身的 A2,A3 也可见；
	// B2 因 clock=2 > cutoff 且非读者自身而不可见。
	snapA := store.Snapshot("A", 4, 2)
	wantAKeys := []string{"A@0", "B@0", "A@1", "B@1", "A@2", "A@3"}
	if !equalStringSlice(snapA.VisibleKeys(), wantAKeys) {
		t.Fatalf("A keys = %v, want %v", snapA.VisibleKeys(), wantAKeys)
	}
	if !snapA.VersionVector.Equal(ssp.VersionVector{"A": 3, "B": 1}) {
		t.Fatalf("A vv = %s, want {A@3,B@1}", snapA.VersionVector.String())
	}
	if snapA.Cutoff != 1 {
		t.Fatalf("cutoff = %d, want 1", snapA.Cutoff)
	}
	if len(snapA.Values) != 1 || snapA.Values[0] != 24 {
		t.Fatalf("A values = %v, want [24] (1+10+1+10+1+1)", snapA.Values)
	}

	// 读者 B，c=3，s=2 -> cutoff=0：仅 A0,B0 为全局前缀；B 自身 B0..B2 全可见。
	snapB := store.Snapshot("B", 3, 2)
	wantBKeys := []string{"A@0", "B@0", "B@1", "B@2"}
	if !equalStringSlice(snapB.VisibleKeys(), wantBKeys) {
		t.Fatalf("B keys = %v, want %v", snapB.VisibleKeys(), wantBKeys)
	}
	if !snapB.VersionVector.Equal(ssp.VersionVector{"A": 0, "B": 2}) {
		t.Fatalf("B vv = %s, want {A@0,B@2}", snapB.VersionVector.String())
	}
	if len(snapB.Values) != 1 || snapB.Values[0] != 31 {
		t.Fatalf("B values = %v, want [31] (A0=1 + B0/B1/B2=10 each)", snapB.Values)
	}

	// s=0、c=2 -> cutoff=1，边界应与上面 A(c=4,s=2) 相同。
	snapStrict := store.Snapshot("A", 2, 0)
	if !equalStringSlice(snapStrict.VisibleKeys(), wantAKeys) {
		t.Fatalf("strict keys = %v, want %v", snapStrict.VisibleKeys(), wantAKeys)
	}

	// 汇总辅助函数与存储快照折叠一致。
	aggregated := ssp.AggregateDeltas([]float64{0}, snapA.Updates)
	if len(aggregated) != 1 || aggregated[0] != snapA.Values[0] {
		t.Fatalf("AggregateDeltas = %v, want %v", aggregated, snapA.Values)
	}
}

// TestCoordinatorSSPGateAndVisibility 以脚本化快慢双 Worker 端到端验证：
// 快节点在 c=s+1 处被闸门阻塞，慢节点推进一步后广播唤醒，
// 且放行快照严格满足 cutoff 可见性 + read-your-writes。
func TestCoordinatorSSPGateAndVisibility(t *testing.T) {
	ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
	defer cancel()

	coord := ssp.NewCoordinator(ssp.Options{Staleness: 2})
	fast, err := coord.Join("fast")
	if err != nil {
		t.Fatal(err)
	}
	slow, err := coord.Join("slow")
	if err != nil {
		t.Fatal(err)
	}

	// 慢节点完成第 0 步后停滞（模拟掉队）。
	slowZero := mustRead(t, slow, ctx, 0)
	if slowZero.Cutoff != -3 {
		t.Fatalf("slow Read(0) cutoff=%d, want -3", slowZero.Cutoff)
	}
	mustCommit(t, slow, 0, 100)

	outcomes := make(chan readOutcome, 32)
	var fastWG sync.WaitGroup
	fastWG.Add(1)
	go func() {
		defer fastWG.Done()
		for c := int64(0); c < 4; c++ {
			snap, readErr := fast.Read(ctx, c)
			if readErr != nil {
				outcomes <- readOutcome{step: c, err: readErr}
				return
			}
			outcomes <- readOutcome{step: c, snap: snap}
			if commitErr := fast.Commit(c, []float64{float64(c + 1)}); commitErr != nil {
				outcomes <- readOutcome{step: c, err: commitErr}
				return
			}
		}
	}()

	// fast 依次通过 c=0,1,2；c=3 时 3-min(0)=3>2 必须阻塞。
	waitWaiters(t, coord, 1, 5*time.Second)
	if got := coord.MinClock(); got != 0 {
		t.Fatalf("min_clock while fast blocked = %d, want 0", got)
	}

	// 慢节点推进到时钟 1：Read(1) 宣告新时钟并重算 min=1、广播。
	slowOne := mustRead(t, slow, ctx, 1)
	if slowOne.MinClock != 1 {
		t.Fatalf("slow Read(1) MinClock=%d, want 1", slowOne.MinClock)
	}
	mustCommit(t, slow, 1, 100)

	outcomesByStep := outcomeByStep(collectOutcomes(t, outcomes, 4, 10*time.Second))
	fastWG.Wait()
	if coord.WaiterCount() != 0 {
		t.Fatalf("waiter count after fast finish = %d, want 0", coord.WaiterCount())
	}

	blocked := outcomesByStep[3]
	if blocked.err != nil {
		t.Fatalf("fast Read(3) after slow advanced: %v", blocked.err)
	}
	snap := blocked.snap
	if snap.MinClock != 1 {
		t.Errorf("unblocked Read(3) MinClock=%d, want 1", snap.MinClock)
	}
	if snap.Cutoff != 0 {
		t.Errorf("Read(3) cutoff=%d, want 0", snap.Cutoff)
	}
	assertKeySet(t, snap.VisibleKeys(), "fast@0", "fast@1", "fast@2", "slow@0")
	if !snap.VersionVector.Equal(ssp.VersionVector{"fast": 2, "slow": 0}) {
		t.Errorf("Read(3) vv=%s, want {fast@2,slow@0}", snap.VersionVector.String())
	}
	if len(snap.Values) != 1 || snap.Values[0] != 106 {
		t.Errorf("Read(3) values=%v, want [106] (100+1+2+3)", snap.Values)
	}

	// 慢节点随后退出不应影响已完成的快节点状态。
	if err := slow.Leave(); err != nil {
		t.Fatal(err)
	}
	if active := coord.ActiveWorkers(); !equalStringSlice(active, []string{"fast"}) {
		t.Errorf("active workers after leave = %v, want [fast]", active)
	}
}

// TestDynamicRemovalUnblocksDeadlock 验证最慢节点被 Evict 或 Leave 后
// min_clock 重算 + 广播能唤醒永久阻塞的快节点，且可见性集合正确。
func TestDynamicRemovalUnblocksDeadlock(t *testing.T) {
	for _, mode := range []string{"evict", "leave"} {
		t.Run(mode, func(t *testing.T) {
			ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
			defer cancel()

			coord := ssp.NewCoordinator(ssp.Options{Staleness: 2})
			fast, err := coord.Join("fast")
			if err != nil {
				t.Fatal(err)
			}
			slow, err := coord.Join("slow")
			if err != nil {
				t.Fatal(err)
			}
			mustRead(t, slow, ctx, 0)
			mustCommit(t, slow, 0, 42)

			outcomes := make(chan readOutcome, 32)
			var wg sync.WaitGroup
			wg.Add(1)
			go func() {
				defer wg.Done()
				for c := int64(0); c < 6; c++ {
					snap, readErr := fast.Read(ctx, c)
					if readErr != nil {
						outcomes <- readOutcome{step: c, err: readErr}
						return
					}
					outcomes <- readOutcome{step: c, snap: snap}
					if commitErr := fast.Commit(c, []float64{float64(c + 1)}); commitErr != nil {
						outcomes <- readOutcome{step: c, err: commitErr}
						return
					}
				}
			}()

			waitWaiters(t, coord, 1, 5*time.Second)
			if got := coord.MinClock(); got != 0 {
				t.Fatalf("min before removal = %d, want 0", got)
			}

			switch mode {
			case "evict":
				reported, evictErr := coord.Evict("slow", ssp.ErrStragglerTimeout)
				if evictErr != nil || !reported {
					t.Fatalf("Evict slow: reported=%v err=%v", reported, evictErr)
				}
			case "leave":
				if leaveErr := coord.Leave("slow"); leaveErr != nil {
					t.Fatalf("Leave slow: %v", leaveErr)
				}
			}

			outcomesByStep := outcomeByStep(collectOutcomes(t, outcomes, 6, 10*time.Second))
			wg.Wait()
			for step, outcome := range outcomesByStep {
				if outcome.err != nil {
					t.Fatalf("fast Read(%d): %v", step, outcome.err)
				}
			}

			unblocked := outcomesByStep[3].snap
			if unblocked.MinClock != 3 {
				t.Errorf("unblocked Read(3) MinClock=%d, want 3 (fast itself becomes min after removal)", unblocked.MinClock)
			}
			assertKeySet(t, unblocked.VisibleKeys(), "fast@0", "fast@1", "fast@2", "slow@0")
			if got := coord.MinClock(); got != 5 {
				t.Errorf("final min_clock=%d, want 5 (fast last step)", got)
			}
			if active := coord.ActiveWorkers(); !equalStringSlice(active, []string{"fast"}) {
				t.Errorf("active=%v, want [fast]", active)
			}
			if coord.WaiterCount() != 0 {
				t.Errorf("WaiterCount=%d, want 0", coord.WaiterCount())
			}

			// 被摘除节点的后续 Read 返回 ErrWorkerInactive 且保留摘除原因链。
			_, readErr := slow.Read(ctx, 1)
			if !errors.Is(readErr, ssp.ErrWorkerInactive) {
				t.Fatalf("removed worker Read error=%v, want ErrWorkerInactive", readErr)
			}
			wantCause := ssp.ErrWorkerLeft
			if mode == "evict" {
				wantCause = ssp.ErrStragglerTimeout
			}
			if !errors.Is(readErr, wantCause) {
				t.Errorf("removed worker error=%v does not wrap %v", readErr, wantCause)
			}
		})
	}
}

// TestVirtualClockStragglerIsolation 用 FakeClock 驱动超时隔离：
// 未到超时不摘除；推进虚拟时间越过阈值后 Reap 摘除最慢停滞节点，
// 被阻塞的快节点随即完成全部步骤。
func TestVirtualClockStragglerIsolation(t *testing.T) {
	fake := ssp.NewFakeClock(time.Unix(1_700_000_000, 0))
	coord := ssp.NewCoordinator(ssp.Options{Staleness: 2, Clock: fake})
	monitor := ssp.NewHealthMonitor(coord, fake, 100*time.Millisecond)

	fast, err := coord.Join("fast")
	if err != nil {
		t.Fatal(err)
	}
	slow, err := coord.Join("slow")
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
	defer cancel()

	mustRead(t, slow, ctx, 0)
	mustCommit(t, slow, 0, 1)

	outcomes := make(chan readOutcome, 32)
	var wg sync.WaitGroup
	wg.Add(1)
	go func() {
		defer wg.Done()
		for c := int64(0); c < 6; c++ {
			snap, readErr := fast.Read(ctx, c)
			if readErr != nil {
				outcomes <- readOutcome{step: c, err: readErr}
				return
			}
			outcomes <- readOutcome{step: c, snap: snap}
			if commitErr := fast.Commit(c, []float64{float64(c)}); commitErr != nil {
				outcomes <- readOutcome{step: c, err: commitErr}
				return
			}
		}
	}()
	waitWaiters(t, coord, 1, 5*time.Second)

	// 虚拟时间推进 50ms：尚在超时阈值内，任何节点都不应被摘除。
	fake.Advance(50 * time.Millisecond)
	if evicted := monitor.Reap(); len(evicted) != 0 {
		t.Fatalf("premature eviction before timeout: %+v", evicted)
	}
	if status, ok := coord.WorkerStatus("slow"); !ok || !status.Active {
		t.Fatal("slow must remain active before timeout")
	}
	if coord.WaiterCount() != 1 {
		t.Fatalf("WaiterCount=%d, want 1 (fast still gated)", coord.WaiterCount())
	}

	// 再推进 60ms（累计无进展 110ms > 100ms）：slow 作为根最慢节点被隔离；
	// fast 正持有阻塞 Read（Waiting>0），健康检查不应误杀等待中的健康节点。
	fake.Advance(60 * time.Millisecond)
	evicted := monitor.Reap()
	if len(evicted) != 1 || evicted[0].Worker != "slow" {
		t.Fatalf("expected exactly [slow] eviction, got %+v", evicted)
	}
	if !errors.Is(evicted[0].Reason, ssp.ErrStragglerTimeout) {
		t.Fatalf("eviction reason=%v, want wrapping ErrStragglerTimeout", evicted[0].Reason)
	}
	if status, _ := coord.WorkerStatus("slow"); status.Active {
		t.Fatal("slow still active after virtual-time reap")
	}

	outcomesByStep := outcomeByStep(collectOutcomes(t, outcomes, 6, 10*time.Second))
	wg.Wait()
	for step, outcome := range outcomesByStep {
		if outcome.err != nil {
			t.Fatalf("fast step %d after isolation: %v", step, outcome.err)
		}
	}
	if coord.WaiterCount() != 0 {
		t.Fatalf("WaiterCount=%d, want 0", coord.WaiterCount())
	}
}

// TestHealthHeartbeatRenewsLiveness 验证心跳可以续期，避免被超时误隔离；
// 停止心跳后虚拟时钟越过阈值仍会摘除。
func TestHealthHeartbeatRenewsLiveness(t *testing.T) {
	fake := ssp.NewFakeClock(time.Unix(1_700_000_100, 0))
	coord := ssp.NewCoordinator(ssp.Options{Staleness: 1, Clock: fake})
	monitor := ssp.NewHealthMonitor(coord, fake, 100*time.Millisecond)
	worker, err := coord.Join("hb")
	if err != nil {
		t.Fatal(err)
	}

	fake.Advance(60 * time.Millisecond)
	if err := worker.Heartbeat(); err != nil {
		t.Fatal(err)
	}
	fake.Advance(60 * time.Millisecond) // 距上次心跳仅 60ms
	if evicted := monitor.Reap(); len(evicted) != 0 {
		t.Fatalf("heartbeat did not renew liveness: %+v", evicted)
	}

	fake.Advance(50 * time.Millisecond) // 距上次心跳 110ms
	evicted := monitor.Reap()
	if len(evicted) != 1 || evicted[0].Worker != "hb" {
		t.Fatalf("expected hb evicted after heartbeat stall, got %+v", evicted)
	}
}

// TestHealthRunLoop 用真实时钟验证 HealthMonitor.Run 周期摘除死节点。
func TestHealthRunLoop(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	coord := ssp.NewCoordinator(ssp.Options{Staleness: 1})
	monitor := ssp.NewHealthMonitor(coord, nil, 80*time.Millisecond)
	stuck, err := coord.Join("stuck")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := stuck.Read(context.Background(), 0); err != nil {
		t.Fatal(err)
	}
	go monitor.Run(ctx, 10*time.Millisecond)

	deadline := time.Now().Add(3 * time.Second)
	for time.Now().Before(deadline) {
		status, ok := coord.WorkerStatus("stuck")
		if ok && !status.Active {
			if !errors.Is(status.Reason, ssp.ErrStragglerTimeout) {
				t.Fatalf("reason=%v, want ErrStragglerTimeout", status.Reason)
			}
			return
		}
		time.Sleep(5 * time.Millisecond)
	}
	t.Fatal("HealthMonitor.Run did not evict stalled worker within 3s")
}

// TestReadContextCancelAndRetry 验证取消阻塞 Read 后计数归零、Worker 仍活跃，
// 慢节点推进后同一步可重试成功。
func TestReadContextCancelAndRetry(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	coord := ssp.NewCoordinator(ssp.Options{Staleness: 2})
	fast, err := coord.Join("fast")
	if err != nil {
		t.Fatal(err)
	}
	slow, err := coord.Join("slow")
	if err != nil {
		t.Fatal(err)
	}

	errCh := make(chan error, 1)
	go func() {
		_, readErr := fast.Read(ctx, 5)
		errCh <- readErr
	}()
	waitWaiters(t, coord, 1, 5*time.Second)
	cancel()

	select {
	case readErr := <-errCh:
		if !errors.Is(readErr, context.Canceled) {
			t.Fatalf("canceled Read error=%v, want context.Canceled", readErr)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("canceled Read did not return")
	}
	waitNoWaiters(t, coord, time.Second)

	if status, ok := coord.WorkerStatus("fast"); !ok || !status.Active {
		t.Fatal("fast worker must remain active after context cancellation")
	}

	// 慢节点推进到时钟 3，使 fast 的 c=5 满足 5-3=2 <= s。
	backend := context.Background()
	for c := int64(0); c <= 3; c++ {
		mustRead(t, slow, backend, c)
		mustCommit(t, slow, c, float64(c))
	}
	snap, err := fast.Read(backend, 5)
	if err != nil {
		t.Fatalf("retry Read(5) after slow advanced: %v", err)
	}
	if snap.MinClock != 3 {
		t.Errorf("retry Read(5) MinClock=%d, want 3", snap.MinClock)
	}
	wantKeys := []string{"slow@0", "slow@1", "slow@2"}
	if !equalStringSlice(snap.VisibleKeys(), wantKeys) {
		t.Errorf("retry keys=%v, want %v (slow@3 beyond cutoff=2 excluded)", snap.VisibleKeys(), wantKeys)
	}
}

// verifySnapshotConsistency 用快照携带的 CommitSeq 取一致日志前缀，
// 独立按可见性规则重算集合/向量/数值，并复核 SSP 闸门与截止定理。
// TestEvictBlockedWaiterWakesWithError 验证被摘除的若是阻塞 Read 自身，
// 广播唤醒后返回带摘除原因链的错误，且等待计数平衡归零。
func TestEvictBlockedWaiterWakesWithError(t *testing.T) {
	coord := ssp.NewCoordinator(ssp.Options{Staleness: 2})
	victim, err := coord.Join("victim")
	if err != nil {
		t.Fatal(err)
	}
	_, err = coord.Join("slow")
	if err != nil {
		t.Fatal(err)
	}

	errCh := make(chan error, 1)
	go func() {
		_, readErr := victim.Read(context.Background(), 5)
		errCh <- readErr
	}()
	waitWaiters(t, coord, 1, 5*time.Second)

	reported, evictErr := coord.Evict("victim", ssp.ErrStragglerTimeout)
	if evictErr != nil || !reported {
		t.Fatalf("Evict victim: reported=%v err=%v", reported, evictErr)
	}
	select {
	case readErr := <-errCh:
		if !errors.Is(readErr, ssp.ErrWorkerInactive) {
			t.Fatalf("blocked Read error=%v, want ErrWorkerInactive", readErr)
		}
		if !errors.Is(readErr, ssp.ErrStragglerTimeout) {
			t.Fatalf("blocked Read error=%v, want wrap ErrStragglerTimeout", readErr)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("evicted blocked Read did not wake")
	}
	waitNoWaiters(t, coord, time.Second)
}

// verifySnapshotConsistency 用快照携带的 CommitSeq 取一致日志前缀，
func verifySnapshotConsistency(t *testing.T, coord *ssp.Coordinator, worker *ssp.Worker, snap *ssp.Snapshot, collector *errCollector) {
	t.Helper()

	if lead := snap.ReadStep - snap.MinClock; lead > coord.Staleness() {
		collector.addf("%s c=%d: SSP bound violated c-min=%d > s=%d",
			worker.ID(), snap.ReadStep, lead, coord.Staleness())
	}
	if snap.Cutoff > snap.MinClock-1 {
		collector.addf("%s c=%d: cutoff=%d not <= min_clock-1=%d",
			worker.ID(), snap.ReadStep, snap.Cutoff, snap.MinClock-1)
	}
	for _, update := range snap.Updates {
		if update.Worker != worker.ID() && update.Clock > snap.Cutoff {
			collector.addf("%s c=%d: non-self update %s@%d beyond cutoff %d",
				worker.ID(), snap.ReadStep, update.Worker, update.Clock, snap.Cutoff)
		}
	}

	all := coord.Store().AllUpdates()
	expected := make([]ssp.Update, 0, len(snap.Updates))
	values := make([]float64, len(snap.Values))
	for _, update := range all {
		if update.Seq > snap.CommitSeq {
			continue
		}
		if update.Clock <= snap.Cutoff || update.Worker == worker.ID() {
			expected = append(expected, update)
			for i, delta := range update.Delta {
				if i < len(values) {
					values[i] += delta
				}
			}
		}
	}

	if len(expected) != len(snap.Updates) {
		collector.addf("%s c=%d: visible count snapshot=%d recomputed=%d (cutoff=%d seq=%d)",
			worker.ID(), snap.ReadStep, len(snap.Updates), len(expected), snap.Cutoff, snap.CommitSeq)
		return
	}
	for i := range expected {
		if expected[i].Seq != snap.Updates[i].Seq {
			collector.addf("%s c=%d: update order/seq mismatch at index %d", worker.ID(), snap.ReadStep, i)
			break
		}
	}
	for i := range snap.Values {
		if snap.Values[i] != values[i] {
			collector.addf("%s c=%d: Values[%d]=%v but recomputed=%v",
				worker.ID(), snap.ReadStep, i, snap.Values[i], values[i])
		}
	}

	expectedVV := ssp.NewVersionVector()
	for _, update := range expected {
		expectedVV.Set(update.Worker, update.Clock)
	}
	if !snap.VersionVector.Equal(expectedVV) {
		collector.addf("%s c=%d: vv=%s recomputed=%s",
			worker.ID(), snap.ReadStep, snap.VersionVector.String(), expectedVV.String())
	}
}

// runFastSlowStress 启动 workers 个并发 Worker，其中约一半为带抖动睡眠的慢节点，
// 其余为无睡眠快节点；每个 Worker 跑 steps 个 SSP 步并对每个快照做独立一致性校验。
func runFastSlowStress(t *testing.T, staleness int64, workers, steps int, slowRatio float64, maxSlowSleep time.Duration) {
	t.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), 120*time.Second)
	defer cancel()

	coord := ssp.NewCoordinator(ssp.Options{Staleness: staleness})
	collector := &errCollector{}
	var commits int64
	var maxLead int64
	var wg sync.WaitGroup

	for i := 0; i < workers; i++ {
		id := fmt.Sprintf("w%02d", i)
		worker, err := coord.Join(id)
		if err != nil {
			t.Fatalf("Join %s: %v", id, err)
		}
		slow := float64(i)/float64(workers) < slowRatio
		wg.Add(1)
		go func(index int, worker *ssp.Worker, slow bool) {
			defer wg.Done()
			rng := rand.New(rand.NewSource(int64(9000 + index)))
			for c := int64(0); c < int64(steps); c++ {
				if slow {
					sleep := time.Duration(1+rng.Intn(int(maxSlowSleep/time.Millisecond))) * time.Millisecond
					time.Sleep(sleep)
				}
				snap, readErr := worker.Read(ctx, c)
				if readErr != nil {
					collector.addf("%s Read(%d): %v", worker.ID(), c, readErr)
					return
				}
				if lead := c - snap.MinClock; lead > atomic.LoadInt64(&maxLead) {
					atomic.StoreInt64(&maxLead, lead)
				}
				verifySnapshotConsistency(t, coord, worker, snap, collector)

				delta := []float64{
					float64(index*steps + int(c)),
					float64(index) + float64(c)*0.01,
				}
				if commitErr := worker.Commit(c, delta); commitErr != nil {
					collector.addf("%s Commit(%d): %v", worker.ID(), c, commitErr)
					return
				}
				atomic.AddInt64(&commits, 1)
			}
		}(i, worker, slow)
	}

	wg.Wait()
	collector.assertClean(t)

	if got := atomic.LoadInt64(&commits); got != int64(workers*steps) {
		t.Fatalf("commits=%d, want %d", got, workers*steps)
	}
	if got := coord.Store().Len(); got != workers*steps {
		t.Fatalf("store len=%d, want %d", got, workers*steps)
	}
	if got := coord.MinClock(); got != int64(steps-1) {
		t.Fatalf("final min_clock=%d, want %d", got, steps-1)
	}
	t.Logf("stress s=%d workers=%d steps=%d max observed lead=%d",
		staleness, workers, steps, atomic.LoadInt64(&maxLead))
}

// TestStressFastSlowRace 高并发快慢节点压测，设计为可在 `go test -race` 下运行：
// 全程断言 c - min_clock <= s 与快照可见性/聚合一致性。
func TestStressFastSlowRace(t *testing.T) {
	runFastSlowStress(t, 3, 16, 80, 0.5, 6*time.Millisecond)
}

// TestStressZeroStalenessBSP 覆盖 s=0 的严格同步边界：快节点每一步都必须
// 等最慢节点追平，验证 update-first 时钟宣告不会造成自引用死锁。
func TestStressZeroStalenessBSP(t *testing.T) {
	runFastSlowStress(t, 0, 8, 25, 0.5, 4*time.Millisecond)
}

// TestMembershipChurn 并发训练期间反复加入/摘除临时 Worker，验证 min_clock
// 重算与广播唤醒不会死锁、不会丢更新，主 Worker 全部跑完。
func TestMembershipChurn(t *testing.T) {
	ctx, cancel := context.WithTimeout(context.Background(), 40*time.Second)
	defer cancel()

	coord := ssp.NewCoordinator(ssp.Options{Staleness: 2})
	const mainCount = 6
	const mainSteps = 40

	var wg sync.WaitGroup
	for i := 0; i < mainCount; i++ {
		worker, err := coord.Join(fmt.Sprintf("main-%d", i))
		if err != nil {
			t.Fatal(err)
		}
		wg.Add(1)
		go func(index int, worker *ssp.Worker) {
			defer wg.Done()
			for c := int64(0); c < mainSteps; c++ {
				snap, readErr := worker.Read(ctx, c)
				if readErr != nil {
					return
				}
				if readErr = worker.Commit(c, []float64{float64(index)}); readErr != nil {
					return
				}
				_ = snap
			}
		}(i, worker)
	}

	for round := 0; round < 12; round++ {
		id := fmt.Sprintf("churn-%02d", round)
		churn, err := coord.Join(id)
		if err != nil {
			t.Fatalf("Join churn %s: %v", id, err)
		}
		// 新节点停在时钟 0，成为临时最慢节点，把主 Worker 闸门压到阻塞。
		time.Sleep(15 * time.Millisecond)
		if round%2 == 0 {
			if reported, evictErr := coord.Evict(id, ssp.ErrEvicted); evictErr != nil || !reported {
				t.Fatalf("Evict churn %s: reported=%v err=%v", id, reported, evictErr)
			}
		} else {
			if leaveErr := churn.Leave(); leaveErr != nil {
				t.Fatalf("Leave churn %s: %v", id, leaveErr)
			}
		}
		time.Sleep(5 * time.Millisecond)
	}

	wg.Wait()
	if storeLen := coord.Store().Len(); storeLen != mainCount*mainSteps {
		t.Errorf("store len=%d, want %d (churn workers committed nothing)", storeLen, mainCount*mainSteps)
	}
	if waiters := coord.WaiterCount(); waiters != 0 {
		t.Errorf("leftover waiters=%d", waiters)
	}
	if active := coord.ActiveWorkers(); len(active) != mainCount {
		t.Errorf("active workers=%v, want %d main workers", active, mainCount)
	}
}
