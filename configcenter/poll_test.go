package configcenter

import (
	"context"
	"fmt"
	"testing"
	"time"
)

type pollResult struct {
	resp *PollResponse
	err  error
}

func pollAsync(c *Center, req PollRequest) <-chan pollResult {
	ch := make(chan pollResult, 1)
	go func() {
		resp, err := c.Poll(context.Background(), req)
		ch <- pollResult{resp: resp, err: err}
	}()
	return ch
}

func waitForWaitingCount(t *testing.T, c *Center, want int, timeout time.Duration) {
	t.Helper()
	deadline := time.Now().Add(timeout)
	for time.Now().Before(deadline) {
		if c.WaitingCount() == want {
			return
		}
		time.Sleep(2 * time.Millisecond)
	}
	t.Fatalf("长轮询客户端注册等待超时: want=%d got=%d", want, c.WaitingCount())
}

func assertWoke(t *testing.T, ch <-chan pollResult, timeout time.Duration) *PollResponse {
	t.Helper()
	select {
	case result := <-ch:
		if result.err != nil {
			t.Fatalf("Poll 返回错误: %v", result.err)
		}
		if result.resp == nil || result.resp.TimedOut {
			t.Fatal("预期长轮询被唤醒返回变更，却超时")
		}
		return result.resp
	case <-time.After(timeout):
		t.Fatal("预期长轮询被唤醒，但在超时时间内未返回")
		return nil
	}
}

func assertTimedOut(t *testing.T, ch <-chan pollResult) *PollResponse {
	t.Helper()
	select {
	case result := <-ch:
		if result.err != nil {
			t.Fatalf("Poll 返回错误: %v", result.err)
		}
		if result.resp == nil || !result.resp.TimedOut {
			t.Fatalf("预期超时且无视图变化，却收到变更: %+v", result.resp)
		}
		return result.resp
	case <-time.After(3 * time.Second):
		t.Fatal("预期轮询超时返回，但未收到响应")
		return nil
	}
}

func vectorFor(t *testing.T, c *Center, ns string, in Instance) map[string]string {
	t.Helper()
	view, err := c.Resolve(ns, in)
	if err != nil {
		t.Fatal(err)
	}
	return map[string]string{ns: view.ReleaseID}
}

// TestPollRuleChangePreciseWakeIsolation 覆盖需求核心：灰度规则变更后，
// 只有最终合成视图确实改变的实例被唤醒；版本边界两侧、区域/环境不符的
// 普通实例必须保持挂起直到超时。
func TestPollRuleChangePreciseWakeIsolation(t *testing.T) {
	c := NewCenter("shop")
	mustNoErr(t, c.CreateNamespace("app"))
	mustNoErr(t, c.PutPublic("app", "shared", "pub")) // rel-1
	mustNoErr(t, c.PutApp("app", "db", "mysql"))      // rel-2

	mustNoErr(t, c.UpsertBranch(&CanaryBranch{ID: "canary", Namespaces: map[string]map[string]Entry{
		"app": {"feature.x": ValueEntry("on")},
	}}))
	mustNoErr(t, c.SetRules([]Rule{{
		ID:       "ver-rule",
		Priority: 1,
		Enabled:  true,
		Match: []Predicate{
			{Key: "env", Op: OpEq, Value: "prod"},
			{Key: "region", Op: OpEq, Value: "cn"},
			{Key: "version", Op: OpSemVer, Value: ">=2.0.0"},
		},
		BranchID: "canary",
	}}))

	clients := map[string]Instance{
		"canary-new":   {InstanceID: "c-new", IP: "10.0.0.1", Env: "prod", Region: "cn", Version: "2.1.0"},
		"boundary":     {InstanceID: "c-bound", Env: "prod", Region: "cn", Version: "2.0.0"}, // 边界包含
		"old-version":  {InstanceID: "c-old", Env: "prod", Region: "cn", Version: "1.9.9"},
		"other-region": {InstanceID: "c-region", Env: "prod", Region: "us", Version: "2.1.0"},
		"other-env":    {InstanceID: "c-env", Env: "test", Region: "cn", Version: "2.1.0"},
	}

	startRound := func() map[string]<-chan pollResult {
		channels := make(map[string]<-chan pollResult, len(clients))
		for name, in := range clients {
			vector := vectorFor(t, c, "app", in)
			channels[name] = pollAsync(c, PollRequest{Instance: in, Vector: vector, Timeout: 700 * time.Millisecond})
		}
		waitForWaitingCount(t, c, len(clients), 2*time.Second)
		return channels
	}

	// 第一轮：版本范围从 >=2.0.0 收紧到 >=3.0.0
	channels := startRound()
	mustNoErr(t, c.SetRules([]Rule{{
		ID:       "ver-rule",
		Priority: 1,
		Enabled:  true,
		Match: []Predicate{
			{Key: "env", Op: OpEq, Value: "prod"},
			{Key: "region", Op: OpEq, Value: "cn"},
			{Key: "version", Op: OpSemVer, Value: ">=3.0.0"},
		},
		BranchID: "canary",
	}}))

	wokeNew := assertWoke(t, channels["canary-new"], 3*time.Second)
	wokeBoundary := assertWoke(t, channels["boundary"], 3*time.Second)
	for _, name := range []string{"old-version", "other-region", "other-env"} {
		assertTimedOut(t, channels[name])
	}

	// 被剔除的灰度实例收到的差量应包含 feature.x 删除，且视图回到主干
	change := wokeNew.Changes["app"]
	if change.ReleaseID != "rel-2" {
		t.Errorf("唤醒后有效令牌应回到主干 rel-2，got %s", change.ReleaseID)
	}
	if _, ok := change.Entries["feature.x"]; ok {
		t.Errorf("规则不再命中后灰度键应消失: %v", change.Entries)
	}
	if !hasDeltaOp(change.Delta, "feature.x", "delete", "") {
		t.Errorf("差量应包含 feature.x delete，got %+v", change.Delta)
	}
	if wokeNew.Changes["app"].Hash == "" || wokeBoundary.Changes["app"].Hash == "" {
		t.Error("唤醒响应应携带内容哈希")
	}

	// 第二轮：放宽区域为 cn/us 且版本回到 >=2.0.0，
	// 此前因区域不符未命中的 other-region 应被精准唤醒
	channels = startRound()
	mustNoErr(t, c.SetRules([]Rule{{
		ID:       "ver-rule",
		Priority: 1,
		Enabled:  true,
		Match: []Predicate{
			{Key: "env", Op: OpEq, Value: "prod"},
			{Key: "region", Op: OpIn, Values: []string{"cn", "us"}},
			{Key: "version", Op: OpSemVer, Value: ">=2.0.0"},
		},
		BranchID: "canary",
	}}))

	phase2Woke := map[string]*PollResponse{
		"canary-new":   assertWoke(t, channels["canary-new"], 3*time.Second),
		"boundary":     assertWoke(t, channels["boundary"], 3*time.Second),
		"other-region": assertWoke(t, channels["other-region"], 3*time.Second),
	}
	assertTimedOut(t, channels["old-version"])
	assertTimedOut(t, channels["other-env"])

	for name, resp := range phase2Woke {
		ch := resp.Changes["app"]
		if ch.ReleaseID != "rel-2|canary:1" {
			t.Errorf("%s 唤醒后令牌应为 rel-2|canary:1，got %s", name, ch.ReleaseID)
		}
		if ch.Entries["feature.x"] != "on" {
			t.Errorf("%s 唤醒后应看到灰度键 feature.x=on，got %v", name, ch.Entries)
		}
	}
	usChange := phase2Woke["other-region"].Changes["app"]
	if !hasDeltaOp(usChange.Delta, "feature.x", "upsert", "on") {
		t.Errorf("新命中实例的差量应包含 feature.x upsert=on，got %+v", usChange.Delta)
	}
}

func hasDeltaOp(ops []EntryOp, key, op, value string) bool {
	for _, item := range ops {
		if item.Key == key && item.Op == op && (value == "" || item.Value == value) {
			return true
		}
	}
	return false
}

// TestCanaryPublishAndBranchUpdateIsolation 验证灰度分支创建/内容变更
// 只唤醒匹配实例，未命中灰度的普通实例不会被无效唤醒。
func TestCanaryPublishAndBranchUpdateIsolation(t *testing.T) {
	c := NewCenter("shop")
	mustNoErr(t, c.CreateNamespace("app"))
	mustNoErr(t, c.PutApp("app", "k", "base")) // rel-1

	gray := Instance{InstanceID: "gray-1", Env: "gray"}
	plain := Instance{InstanceID: "plain-1", Env: "prod"}

	// 先挂轮询，再创建分支（此时尚无规则引用）
	grayCh := pollAsync(c, PollRequest{Instance: gray, Vector: vectorFor(t, c, "app", gray), Timeout: 800 * time.Millisecond})
	plainCh := pollAsync(c, PollRequest{Instance: plain, Vector: vectorFor(t, c, "app", plain), Timeout: 800 * time.Millisecond})
	waitForWaitingCount(t, c, 2, 2*time.Second)

	mustNoErr(t, c.UpsertBranch(&CanaryBranch{ID: "b", Namespaces: map[string]map[string]Entry{
		"app": {"k": ValueEntry("canary")},
	}}))
	// 分支存在但没有规则：任何实例视图都不变
	assertTimedOut(t, grayCh)
	assertTimedOut(t, plainCh)

	// 规则上线：仅 gray 命中
	grayCh = pollAsync(c, PollRequest{Instance: gray, Vector: vectorFor(t, c, "app", gray), Timeout: 800 * time.Millisecond})
	plainCh = pollAsync(c, PollRequest{Instance: plain, Vector: vectorFor(t, c, "app", plain), Timeout: 800 * time.Millisecond})
	waitForWaitingCount(t, c, 2, 2*time.Second)
	mustNoErr(t, c.UpsertRule(&Rule{ID: "r", Priority: 1, Enabled: true, Match: []Predicate{{Key: "env", Op: OpEq, Value: "gray"}}, BranchID: "b"}))

	grayResp := assertWoke(t, grayCh, 3*time.Second)
	assertTimedOut(t, plainCh)
	grayChange := grayResp.Changes["app"]
	if grayChange.ReleaseID != "rel-1|b:1" || grayChange.Entries["k"] != "canary" {
		t.Fatalf("灰度实例应收到 b:1 视图，got %+v", grayChange)
	}

	// 分支内容更新到 revision 2：只唤醒持有旧灰度令牌的匹配实例
	grayCh = pollAsync(c, PollRequest{Instance: gray, Vector: map[string]string{"app": grayChange.ReleaseID}, Timeout: 800 * time.Millisecond})
	plainCh = pollAsync(c, PollRequest{Instance: plain, Vector: vectorFor(t, c, "app", plain), Timeout: 800 * time.Millisecond})
	waitForWaitingCount(t, c, 2, 2*time.Second)
	mustNoErr(t, c.UpsertBranch(&CanaryBranch{ID: "b", Namespaces: map[string]map[string]Entry{
		"app": {"k": ValueEntry("canary-v2"), "j": ValueEntry("new")},
	}}))

	updated := assertWoke(t, grayCh, 3*time.Second)
	assertTimedOut(t, plainCh)
	change := updated.Changes["app"]
	if change.ReleaseID != "rel-1|b:2" {
		t.Fatalf("分支更新后令牌应为 rel-1|b:2，got %s", change.ReleaseID)
	}
	if change.Entries["k"] != "canary-v2" || change.Entries["j"] != "new" {
		t.Fatalf("分支新内容不符: %v", change.Entries)
	}
	if !hasDeltaOp(change.Delta, "k", "upsert", "canary-v2") || !hasDeltaOp(change.Delta, "j", "upsert", "new") {
		t.Errorf("差量应包含 k 更新与 j 新增，got %+v", change.Delta)
	}
}

// TestPollImmediateStaleVectorAndTimeout 验证过期向量立即返回差量，
// 当前向量则挂起到超时。
func TestPollImmediateStaleVectorAndTimeout(t *testing.T) {
	c := NewCenter("shop")
	mustNoErr(t, c.CreateNamespace("app"))
	mustNoErr(t, c.PutApp("app", "k", "v1")) // rel-1
	in := Instance{InstanceID: "i1"}
	stale := vectorFor(t, c, "app", in)

	mustNoErr(t, c.PutApp("app", "k", "v2")) // rel-2

	start := time.Now()
	resp, err := c.Poll(context.Background(), PollRequest{Instance: in, Vector: stale, Timeout: 5 * time.Second})
	elapsed := time.Since(start)
	if err != nil {
		t.Fatal(err)
	}
	if resp.TimedOut || len(resp.Changes) != 1 {
		t.Fatalf("过期向量应立即返回变更，got %+v", resp)
	}
	if elapsed > 500*time.Millisecond {
		t.Fatalf("过期向量不应挂起，耗时 %v", elapsed)
	}
	change := resp.Changes["app"]
	if change.ReleaseID != "rel-2" || change.Entries["k"] != "v2" {
		t.Fatalf("立即差量内容不符: %+v", change)
	}
	if !hasDeltaOp(change.Delta, "k", "upsert", "v2") {
		t.Errorf("应返回 k v1->v2 差量，got %+v", change.Delta)
	}

	current := map[string]string{"app": "rel-2"}
	start = time.Now()
	resp, err = c.Poll(context.Background(), PollRequest{Instance: in, Vector: current, Timeout: 200 * time.Millisecond})
	if err != nil {
		t.Fatal(err)
	}
	if !resp.TimedOut {
		t.Fatalf("当前向量应超时无变化，got %+v", resp.Changes)
	}
	if d := time.Since(start); d < 150*time.Millisecond {
		t.Fatalf("长轮询应挂起至超时，实际仅 %v", d)
	}
}

// TestRollbackWakesClientsWithConsistentView 验证回滚通过长轮询精准推送，
// 且返回的合成视图与历史 Release 严格一致。
func TestRollbackWakesClientsWithConsistentView(t *testing.T) {
	c := NewCenter("shop")
	mustNoErr(t, c.CreateNamespace("app"))
	mustNoErr(t, c.PutApp("app", "k", "v1")) // rel-1
	mustNoErr(t, c.PutApp("app", "k", "v2")) // rel-2
	mustNoErr(t, c.UpsertBranch(&CanaryBranch{ID: "b", Namespaces: map[string]map[string]Entry{
		"app": {"canary": ValueEntry("yes")},
	}}))
	mustNoErr(t, c.UpsertRule(&Rule{ID: "r", Enabled: true, Match: []Predicate{{Key: "env", Op: OpEq, Value: "gray"}}, BranchID: "b"}))

	gray := Instance{InstanceID: "g1", Env: "gray"}
	plain := Instance{InstanceID: "p1", Env: "prod"}
	grayVector := vectorFor(t, c, "app", gray)   // rel-2|b:1
	plainVector := vectorFor(t, c, "app", plain) // rel-2
	if grayVector["app"] != "rel-2|b:1" || plainVector["app"] != "rel-2" {
		t.Fatalf("初始向量不符: gray=%v plain=%v", grayVector, plainVector)
	}

	grayCh := pollAsync(c, PollRequest{Instance: gray, Vector: grayVector, Timeout: 2 * time.Second})
	plainCh := pollAsync(c, PollRequest{Instance: plain, Vector: plainVector, Timeout: 2 * time.Second})
	waitForWaitingCount(t, c, 2, 2*time.Second)

	if _, err := c.Rollback("app", "rel-1"); err != nil {
		t.Fatal(err)
	}

	grayResp := assertWoke(t, grayCh, 3*time.Second)
	plainResp := assertWoke(t, plainCh, 3*time.Second)

	grayChange := grayResp.Changes["app"]
	wantGray := map[string]string{"k": "v1", "canary": "yes"} // rel-1 主干 + 仍生效的灰度分支
	if !mapsEqual(grayChange.Entries, wantGray) {
		t.Fatalf("回滚后灰度视图应与历史+分支一致:\n got=%v\nwant=%v", grayChange.Entries, wantGray)
	}
	if grayChange.ReleaseID != "rel-1|b:1" {
		t.Fatalf("回滚后灰度令牌应为 rel-1|b:1，got %s", grayChange.ReleaseID)
	}
	plainChange := plainResp.Changes["app"]
	if !mapsEqual(plainChange.Entries, map[string]string{"k": "v1"}) {
		t.Fatalf("回滚后普通视图应等于 rel-1 快照，got %v", plainChange.Entries)
	}
	if plainChange.ReleaseID != "rel-1" {
		t.Fatalf("回滚后普通令牌应为 rel-1，got %s", plainChange.ReleaseID)
	}
	if !hasDeltaOp(grayChange.Delta, "k", "upsert", "v1") {
		t.Errorf("回滚差量应包含 k 回到 v1，got %+v", grayChange.Delta)
	}
}

// TestPollFanOutPreciseIsolationScale 以 2 万实例验证扇出效率与精准隔离：
// 仅 env=canary 的约 1/7 实例因规则上线被唤醒，其余必须超时且不被无效唤醒。
func TestPollFanOutPreciseIsolationScale(t *testing.T) {
	if testing.Short() {
		t.Skip("规模扇出测试在 -short 模式下跳过")
	}
	const total = 20000
	c := NewCenter("scale-app")
	mustNoErr(t, c.CreateNamespace("cfg"))
	mustNoErr(t, c.PutApp("cfg", "base", "v")) // rel-1
	mustNoErr(t, c.UpsertBranch(&CanaryBranch{ID: "gray", Namespaces: map[string]map[string]Entry{
		"cfg": {"feat": ValueEntry("on")},
	}}))

	channels := make([]<-chan pollResult, total)
	expectedMatched := make([]bool, total)
	wantMatchedCount := 0
	for i := 0; i < total; i++ {
		env := "prod"
		if i%7 == 0 {
			env = "canary"
			wantMatchedCount++
		}
		in := Instance{
			InstanceID: fmt.Sprintf("inst-%05d", i),
			IP:         fmt.Sprintf("10.%d.%d.%d", (i>>16)&0xff, (i>>8)&0xff, i&0xff),
			Env:        env,
			Region:     "cn",
			Version:    "1.0.0",
		}
		expectedMatched[i] = env == "canary"
		vector := vectorFor(t, c, "cfg", in) // 规则尚未上线，全部为 rel-1
		channels[i] = pollAsync(c, PollRequest{
			Instance: in,
			Vector:   vector,
			Timeout:  4 * time.Second,
		})
	}
	waitForWaitingCount(t, c, total, 30*time.Second)

	// 单条规则上线：广播扇出 2 万等待者
	mustNoErr(t, c.UpsertRule(&Rule{
		ID: "env-gray", Priority: 1, Enabled: true,
		Match:    []Predicate{{Key: "env", Op: OpEq, Value: "canary"}},
		BranchID: "gray",
	}))

	type outcome struct {
		index int
		res   pollResult
	}
	outcomes := make(chan outcome, total)
	for i, ch := range channels {
		go func(index int, ch <-chan pollResult) {
			outcomes <- outcome{index: index, res: <-ch}
		}(i, ch)
	}

	woke, timedOut := 0, 0
	collectDeadline := time.Now().Add(30 * time.Second)
	for received := 0; received < total; received++ {
		var o outcome
		select {
		case o = <-outcomes:
		case <-time.After(time.Until(collectDeadline)):
			t.Fatalf("收集扇出结果超时: received=%d woke=%d timeout=%d waiting=%d", received, woke, timedOut, c.WaitingCount())
		}
		if o.res.err != nil {
			t.Fatalf("实例 %d Poll 错误: %v", o.index, o.res.err)
		}
		if o.res.resp.TimedOut {
			if expectedMatched[o.index] {
				t.Errorf("灰度实例 %d 应被唤醒却超时", o.index)
			}
			timedOut++
			continue
		}
		if !expectedMatched[o.index] {
			t.Errorf("普通实例 %d（%s）被灰度规则无效唤醒", o.index, fmt.Sprintf("inst-%05d", o.index))
		}
		change := o.res.resp.Changes["cfg"]
		if change.ReleaseID != "rel-1|gray:1" || change.Entries["feat"] != "on" {
			t.Errorf("灰度实例 %d 唤醒内容不符: %+v", o.index, change)
		}
		woke++
	}
	if woke != wantMatchedCount {
		t.Errorf("唤醒数=%d, 期望灰度匹配数=%d", woke, wantMatchedCount)
	}
	if timedOut != total-wantMatchedCount {
		t.Errorf("超时数=%d, 期望=%d", timedOut, total-wantMatchedCount)
	}
	waitForWaitingCount(t, c, 0, 5*time.Second)
}

// TestPollPromoteNotifiesAllClients 验证灰度转正生成新 ReleaseID 后，
// 灰度实例与普通实例的长轮询都被唤醒，并拿到原子合并后的全量视图。
func TestPollPromoteNotifiesAllClients(t *testing.T) {
	c := NewCenter("shop")
	const ns = "app"
	mustNoErr(t, c.CreateNamespace(ns))
	mustNoErr(t, c.PutApp(ns, "k", "base")) // rel-1
	mustNoErr(t, c.PutApp(ns, "db", "app")) // rel-2
	mustNoErr(t, c.UpsertBranch(&CanaryBranch{ID: "b", Namespaces: map[string]map[string]Entry{
		ns: {"k": ValueEntry("canary"), "new": ValueEntry("x")},
	}}))
	mustNoErr(t, c.UpsertRule(&Rule{
		ID: "r", Enabled: true,
		Match:    []Predicate{{Key: "env", Op: OpEq, Value: "gray"}},
		BranchID: "b",
	}))

	gray := Instance{InstanceID: "g1", Env: "gray"}
	plain := Instance{InstanceID: "p1", Env: "prod"}
	grayVector := vectorFor(t, c, ns, gray)   // rel-2|b:1
	plainVector := vectorFor(t, c, ns, plain) // rel-2
	if grayVector[ns] != "rel-2|b:1" || plainVector[ns] != "rel-2" {
		t.Fatalf("初始向量不符: gray=%v plain=%v", grayVector, plainVector)
	}

	grayCh := pollAsync(c, PollRequest{Instance: gray, Vector: grayVector, Timeout: 2 * time.Second})
	plainCh := pollAsync(c, PollRequest{Instance: plain, Vector: plainVector, Timeout: 2 * time.Second})
	waitForWaitingCount(t, c, 2, 2*time.Second)

	promotion, err := c.PromoteBranch("b")
	if err != nil {
		t.Fatal(err)
	}
	newReleaseID := promotion.Releases[ns].ID
	if newReleaseID != "rel-3" {
		t.Fatalf("转正应生成 rel-3，got %s", newReleaseID)
	}

	grayResp := assertWoke(t, grayCh, 3*time.Second)
	plainResp := assertWoke(t, plainCh, 3*time.Second)

	plainChange := plainResp.Changes[ns]
	if plainChange.ReleaseID != newReleaseID {
		t.Fatalf("普通实例有效令牌应为新主干 %s，got %s", newReleaseID, plainChange.ReleaseID)
	}
	if !mapsEqual(plainChange.Entries, map[string]string{"k": "canary", "db": "app", "new": "x"}) {
		t.Fatalf("普通实例转正后应获得全量合并视图，got %v", plainChange.Entries)
	}
	if !hasDeltaOp(plainChange.Delta, "k", "upsert", "canary") ||
		!hasDeltaOp(plainChange.Delta, "new", "upsert", "x") {
		t.Errorf("普通实例差量应包含 k 覆盖与 new 新增，got %+v", plainChange.Delta)
	}

	grayChange := grayResp.Changes[ns]
	if grayChange.ReleaseID != "rel-3|b:1" {
		t.Fatalf("灰度实例令牌应随主干升级为 rel-3|b:1，got %s", grayChange.ReleaseID)
	}
	if grayChange.Entries["k"] != "canary" || grayChange.Entries["new"] != "x" {
		t.Fatalf("灰度实例转正后内容应保持，got %v", grayChange.Entries)
	}
}
