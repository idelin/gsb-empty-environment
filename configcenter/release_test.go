package configcenter

import (
	"errors"
	"sync"
	"testing"
)

func TestPromoteBranchAtomicallyCreatesImmutableRelease(t *testing.T) {
	c := NewCenter("shop")
	mustNoErr(t, c.CreateNamespace("app"))
	mustNoErr(t, c.CreateNamespace("other"))

	// app 主干历史：rel-1 / rel-2 / rel-3
	mustNoErr(t, c.PutApp("app", "base", "v1"))
	mustNoErr(t, c.PutApp("app", "gone", "exists"))
	mustNoErr(t, c.PutApp("app", "base", "v2"))
	rel3, ok := c.CurrentRelease("app")
	if !ok || rel3.ID != "rel-3" {
		t.Fatalf("当前应为 rel-3，got %+v ok=%v", rel3, ok)
	}
	// other 命名空间 rel-1
	mustNoErr(t, c.PutApp("other", "x", "old"))

	branchDelta := map[string]map[string]Entry{
		"app": {
			"canary.key": {Value: "on"},
			"base":       {Value: "canary-v"},
			"gone":       {Tombstone: true}, // 转正时墓碑一并折叠进主干
		},
		"other": {
			"x": {Value: "new"},
		},
	}
	mustNoErr(t, c.UpsertBranch(&CanaryBranch{ID: "b1", Namespaces: branchDelta}))
	mustNoErr(t, c.UpsertRule(&Rule{
		ID: "gray-rule", Priority: 1, Enabled: true,
		Match:    []Predicate{{Key: "env", Op: OpEq, Value: "gray"}},
		BranchID: "b1",
	}))

	gray := Instance{InstanceID: "g1", Env: "gray"}
	before, err := c.Resolve("app", gray)
	if err != nil {
		t.Fatal(err)
	}
	if before.ReleaseID != "rel-3|b1:1" {
		t.Fatalf("灰度有效令牌应为 rel-3|b1:1，got %s", before.ReleaseID)
	}
	if !mapsEqual(before.Entries, map[string]string{"base": "canary-v", "canary.key": "on"}) {
		t.Fatalf("转正前灰度视图不符: %v", before.Entries)
	}

	// 执行转正：跨两个命名空间的原子事务
	result, err := c.PromoteBranch("b1")
	if err != nil {
		t.Fatal(err)
	}
	if len(result.Releases) != 2 {
		t.Fatalf("应生成 2 个命名空间新 Release，got %d", len(result.Releases))
	}
	appPromoted := result.Releases["app"]
	otherPromoted := result.Releases["other"]
	if appPromoted == nil || appPromoted.ID != "rel-4" {
		t.Fatalf("app 转正应生成 rel-4，got %+v", appPromoted)
	}
	if otherPromoted == nil || otherPromoted.ID != "rel-2" {
		t.Fatalf("other 转正应生成 rel-2，got %+v", otherPromoted)
	}

	// 主干当前指针切换到新不可变 Release
	currentApp, _ := c.CurrentRelease("app")
	if currentApp.ID != "rel-4" {
		t.Fatalf("app 当前指针应为 rel-4，got %s", currentApp.ID)
	}
	currentOther, _ := c.CurrentRelease("other")
	if currentOther.ID != "rel-2" {
		t.Fatalf("other 当前指针应为 rel-2，got %s", currentOther.ID)
	}

	// 全量转正：普通实例（不再命中灰度）现在也能看到折叠进主干的内容，
	// 且墓碑在主干层持续生效。
	ordinary, err := c.Resolve("app", Instance{InstanceID: "o1", Env: "prod"})
	if err != nil {
		t.Fatal(err)
	}
	if !mapsEqual(ordinary.Entries, map[string]string{"base": "canary-v", "canary.key": "on"}) {
		t.Fatalf("转正后普通实例应获得全量配置，got %v", ordinary.Entries)
	}
	otherView, err := c.Resolve("other", Instance{InstanceID: "o2"})
	if err != nil {
		t.Fatal(err)
	}
	if otherView.Entries["x"] != "new" {
		t.Fatalf("other 命名空间转正内容不符: %v", otherView.Entries)
	}

	// 灰度实例内容哈希与转正前一致（内容不变），但有效 ReleaseID 因主干新版本变化
	afterGray, err := c.Resolve("app", gray)
	if err != nil {
		t.Fatal(err)
	}
	if afterGray.Hash != before.Hash {
		t.Error("转正折叠内容相同，灰度视图内容哈希应不变")
	}
	if afterGray.ReleaseID != "rel-4|b1:1" {
		t.Fatalf("转正后灰度有效令牌应切换主干版本，got %s", afterGray.ReleaseID)
	}

	// Release 不可变：后续变更不得修改已发布快照
	mustNoErr(t, c.PutApp("app", "canary.key", "later")) // rel-5
	if appPromoted.App["canary.key"].Value != "on" {
		t.Errorf("历史 Release 快照被篡改: %+v", appPromoted.App["canary.key"])
	}
	if !appPromoted.App["gone"].Tombstone {
		t.Error("转正 Release 中的墓碑快照必须保持")
	}
	history := c.Releases("app")
	if len(history) != 5 {
		t.Fatalf("app 应有 5 个历史 Release，got %d", len(history))
	}
	if history[2].ID != "rel-3" || history[2].App["base"].Value != "v2" {
		t.Errorf("历史 rel-3 快照应保持 base=v2，got %+v", history[2].App)
	}
}

func TestPromoteUnknownBranchIsAtomicNoOp(t *testing.T) {
	c := NewCenter("app")
	mustNoErr(t, c.CreateNamespace("ns"))
	mustNoErr(t, c.PutApp("ns", "k", "v"))
	before, _ := c.CurrentRelease("ns")

	if _, err := c.PromoteBranch("ghost"); !errors.Is(err, ErrBranchNotFound) {
		t.Fatalf("转正不存在分支应返回 ErrBranchNotFound，got %v", err)
	}
	after, _ := c.CurrentRelease("ns")
	if after.ID != before.ID {
		t.Fatal("失败的转正不得产生新 Release 或移动指针")
	}
}

func TestRollbackToArbitraryHistoricalRelease(t *testing.T) {
	c := NewCenter("app")
	mustNoErr(t, c.CreateNamespace("app"))

	mustNoErr(t, c.PutApp("app", "k", "v1"))    // rel-1: {k:v1}
	mustNoErr(t, c.PutApp("app", "add", "two")) // rel-2: {k:v1, add:two}
	mustNoErr(t, c.PutApp("app", "k", "v2"))    // rel-3: {k:v2, add:two}

	// 回滚到最早的 rel-1
	target, err := c.Rollback("app", "rel-1")
	if err != nil {
		t.Fatal(err)
	}
	if target.ID != "rel-1" {
		t.Fatalf("回滚目标应为 rel-1，got %s", target.ID)
	}
	current, _ := c.CurrentRelease("app")
	if current.ID != "rel-1" {
		t.Fatalf("回滚后当前指针应为 rel-1，got %s", current.ID)
	}
	view, err := c.Resolve("app", Instance{InstanceID: "i1"})
	if err != nil {
		t.Fatal(err)
	}
	if want := map[string]string{"k": "v1"}; !mapsEqual(view.Entries, want) {
		t.Fatalf("回滚到 rel-1 后合成视图必须与历史一致:\n got=%v\nwant=%v", view.Entries, want)
	}
	if view.ReleaseID != "rel-1" {
		t.Fatalf("回滚后有效 ReleaseID 应为 rel-1，got %s", view.ReleaseID)
	}

	// 一键回滚到中间版本 rel-2（k 仍为 v1，add 已存在）
	if _, err := c.Rollback("app", "rel-2"); err != nil {
		t.Fatal(err)
	}
	view, _ = c.Resolve("app", Instance{InstanceID: "i1"})
	if want := map[string]string{"k": "v1", "add": "two"}; !mapsEqual(view.Entries, want) {
		t.Fatalf("回滚到 rel-2 后视图不一致:\n got=%v\nwant=%v", view.Entries, want)
	}

	// 一键回滚到最新历史 rel-3（k=v2）
	if _, err := c.Rollback("app", "rel-3"); err != nil {
		t.Fatal(err)
	}
	view, _ = c.Resolve("app", Instance{InstanceID: "i1"})
	if want := map[string]string{"k": "v2", "add": "two"}; !mapsEqual(view.Entries, want) {
		t.Fatalf("回滚到 rel-3 后视图不一致:\n got=%v\nwant=%v", view.Entries, want)
	}

	// 回滚后再修改：基于恢复的 rel-3 层继续发布，序号单调且内容连贯
	mustNoErr(t, c.PutApp("app", "k", "v4")) // rel-4
	current, _ = c.CurrentRelease("app")
	if current.ID != "rel-4" {
		t.Fatalf("回滚后新发应为 rel-4，got %s", current.ID)
	}
	view, _ = c.Resolve("app", Instance{InstanceID: "i1"})
	if want := map[string]string{"k": "v4", "add": "two"}; !mapsEqual(view.Entries, want) {
		t.Fatalf("回滚后继续变更的合成视图不符: %v", view.Entries)
	}

	// 错误路径
	if _, err := c.Rollback("app", "rel-999"); !errors.Is(err, ErrReleaseNotFound) {
		t.Fatalf("回滚不存在 Release 应返回 ErrReleaseNotFound，got %v", err)
	}
	if _, err := c.Rollback("missing-ns", "rel-1"); !errors.Is(err, ErrNamespaceNotFound) {
		t.Fatalf("回滚未知命名空间应返回 ErrNamespaceNotFound，got %v", err)
	}
}

func TestRollbackRestoresTombstoneSemantics(t *testing.T) {
	c := NewCenter("app")
	mustNoErr(t, c.CreateNamespace("ns"))
	mustNoErr(t, c.PutPublic("ns", "keep", "pub"))
	mustNoErr(t, c.PutApp("ns", "secret", "x"))    // rel-2: secret=x
	mustNoErr(t, c.TombstoneApp("ns", "secret"))   // rel-3: secret 被墓碑屏蔽
	mustNoErr(t, c.PutApp("ns", "secret", "back")) // rel-4: secret=back

	viewRel4, _ := c.Resolve("ns", Instance{InstanceID: "i"})
	if viewRel4.Entries["secret"] != "back" {
		t.Fatalf("rel-4 secret 应为 back，got %v", viewRel4.Entries)
	}

	// 先回滚到墓碑前的 rel-2：secret 恢复为历史值 x
	if _, err := c.Rollback("ns", "rel-2"); err != nil {
		t.Fatal(err)
	}
	viewValue, _ := c.Resolve("ns", Instance{InstanceID: "i"})
	if viewValue.Entries["secret"] != "x" {
		t.Fatalf("回滚到 rel-2 后 secret 应为 x，got %q", viewValue.Entries["secret"])
	}
	if viewValue.Entries["keep"] != "pub" {
		t.Fatal("回滚不得丢失低层继承键")
	}

	// 再回滚到带墓碑的 rel-3：墓碑语义必须完整恢复
	if _, err := c.Rollback("ns", "rel-3"); err != nil {
		t.Fatal(err)
	}
	viewAfter, _ := c.Resolve("ns", Instance{InstanceID: "i"})
	if _, ok := viewAfter.Entries["secret"]; ok {
		t.Fatal("回滚到带墓碑的历史版本后，键必须再次被屏蔽")
	}
	if viewAfter.Entries["keep"] != "pub" {
		t.Fatal("回滚不得丢失低层继承键")
	}
}

func TestPromoteConcurrentResolvers(t *testing.T) {
	c := NewCenter("app")
	mustNoErr(t, c.CreateNamespace("ns"))
	mustNoErr(t, c.PutApp("ns", "k", "v1"))
	mustNoErr(t, c.UpsertBranch(&CanaryBranch{ID: "b", Namespaces: map[string]map[string]Entry{
		"ns": {"k": ValueEntry("canary")},
	}}))
	mustNoErr(t, c.UpsertRule(&Rule{ID: "r", Enabled: true, BranchID: "b"}))

	var wg sync.WaitGroup
	for g := 0; g < 8; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			in := Instance{InstanceID: "reader", Env: map[bool]string{true: "gray", false: "prod"}[g%2 == 0]}
			for i := 0; i < 200; i++ {
				view, err := c.Resolve("ns", in)
				if err != nil {
					t.Errorf("Resolve 并发错误: %v", err)
					return
				}
				if view.Entries == nil || view.ReleaseID == "" || view.Hash == "" {
					t.Errorf("并发视图不完整: %+v", view)
					return
				}
			}
		}(g)
	}
	for p := 0; p < 20; p++ {
		if _, err := c.PromoteBranch("b"); err != nil {
			t.Fatal(err)
		}
	}
	wg.Wait()
}
