package configcenter

import (
	"hash/fnv"
	"testing"
)

func TestCanaryBucketFormulaAndDeterminism(t *testing.T) {
	app, instanceID, salt := "shop", "inst-42", "salt-xyz"

	// 严格对照规范公式 FNV-1a-64(app + instanceID + salt) % 10000
	h := fnv.New64a()
	_, _ = h.Write([]byte(app + instanceID + salt))
	wantBucket := h.Sum64() % 10000

	if got := CanaryBucket(app, instanceID, salt); got != wantBucket {
		t.Fatalf("CanaryBucket=%d, 期望公式值 %d", got, wantBucket)
	}
	for i := 0; i < 10; i++ {
		if CanaryBucket(app, instanceID, salt) != wantBucket {
			t.Fatal("同一输入的桶号必须确定")
		}
	}
	if b := CanaryBucket(app, instanceID, salt); b >= 10000 {
		t.Fatalf("桶号 %d 越界", b)
	}

	// 权重边界
	if InPercent(app, instanceID, salt, 0) {
		t.Error("weight=0 必须永不命中")
	}
	if InPercent(app, instanceID, salt, -1) {
		t.Error("负 weight 必须永不命中")
	}
	if !InPercent(app, instanceID, salt, 10000) {
		t.Error("weight=10000 必须全量命中")
	}
	if !InPercent(app, instanceID, salt, 10001) {
		t.Error("weight>10000 必须全量命中")
	}
	// 桶边界一致性：bucket < weight 与直接比较一致
	weight := int(wantBucket) + 1
	if !InPercent(app, instanceID, salt, weight) {
		t.Errorf("weight=%d 应覆盖桶号 %d", weight, wantBucket)
	}
	if InPercent(app, instanceID, salt, int(wantBucket)) {
		t.Errorf("weight=%d 不应覆盖桶号 %d（严格小于）", wantBucket, wantBucket)
	}
}

func TestCanaryBucketDistribution(t *testing.T) {
	const total = 40000
	const weight = 1000 // 10%
	hits := 0
	for i := 0; i < total; i++ {
		id := "instance-" + itoa(i)
		if InPercent("shop", id, "rollout-2026", weight) {
			hits++
		}
	}
	ratio := float64(hits) / total
	if ratio < 0.08 || ratio > 0.12 {
		t.Fatalf("10%% 灰度实际比例 %.4f (%d/%d) 超出容差", ratio, hits, total)
	}
}

func itoa(n int) string {
	if n == 0 {
		return "0"
	}
	var buf [20]byte
	i := len(buf)
	for n > 0 {
		i--
		buf[i] = byte('0' + n%10)
		n /= 10
	}
	return string(buf[i:])
}

func TestCompositePredicates(t *testing.T) {
	rule := Rule{
		ID:      "composite",
		Enabled: true,
		Match: []Predicate{
			{Key: "env", Op: OpEq, Value: "prod"},
			{Key: "region", Op: OpIn, Values: []string{"cn", "sg"}},
			{Key: "ip", Op: OpPrefix, Value: "10.2."},
			{Key: "version", Op: OpSemVer, Value: ">=2.0.0 <3.0.0"},
		},
		BranchID: "b",
	}
	hit := Instance{
		AppID: "app", InstanceID: "i1", IP: "10.2.3.4",
		Env: "prod", Region: "cn", Version: "2.4.1",
	}
	if !rule.Matches(hit) {
		t.Error("全部谓词成立时应命中")
	}

	missCases := []Instance{
		{InstanceID: "i2", IP: "10.2.3.4", Env: "test", Region: "cn", Version: "2.4.1"},       // env 不符
		{InstanceID: "i3", IP: "10.2.3.4", Env: "prod", Region: "us", Version: "2.4.1"},       // region 不在集合
		{InstanceID: "i4", IP: "10.9.3.4", Env: "prod", Region: "cn", Version: "2.4.1"},       // ip 前缀不符
		{InstanceID: "i5", IP: "10.2.3.4", Env: "prod", Region: "cn", Version: "3.0.0"},       // 版本超出区间
		{InstanceID: "i6", IP: "10.2.3.4", Env: "prod", Region: "cn", Version: "1.9.9"},       // 版本低于区间
		{InstanceID: "i7", IP: "10.2.3.4", Env: "prod", Region: "cn", Version: "bad-version"}, // 非法版本
	}
	for i, miss := range missCases {
		if rule.Matches(miss) {
			t.Errorf("用例 %d 不应命中复合规则: %+v", i, miss)
		}
	}

	// 停用规则永不命中
	disabled := rule
	disabled.Enabled = false
	if disabled.Matches(hit) {
		t.Error("停用规则不应命中")
	}
}

func TestRulePriorityFirstMatchAndPercentFallthrough(t *testing.T) {
	c := NewCenter("app")
	if err := c.CreateNamespace("ns"); err != nil {
		t.Fatal(err)
	}
	mustNoErr(t, c.PutApp("ns", "seed", "base")) // 产生初始主干 Release rel-1
	if err := c.UpsertBranch(&CanaryBranch{ID: "b-high", Namespaces: map[string]map[string]Entry{
		"ns": {"k": ValueEntry("high")},
	}}); err != nil {
		t.Fatal(err)
	}
	if err := c.UpsertBranch(&CanaryBranch{ID: "b-low", Namespaces: map[string]map[string]Entry{
		"ns": {"k": ValueEntry("low")},
	}}); err != nil {
		t.Fatal(err)
	}

	in := Instance{InstanceID: "inst-1", Env: "prod"}

	// 高优先级（Priority=1）规则全量命中 b-high；低优先级规则也匹配但不应被选中
	if err := c.SetRules([]Rule{
		{ID: "r-low", Priority: 10, Enabled: true, Match: []Predicate{{Key: "env", Op: OpEq, Value: "prod"}}, BranchID: "b-low"},
		{ID: "r-high", Priority: 1, Enabled: true, Match: []Predicate{{Key: "env", Op: OpEq, Value: "prod"}}, BranchID: "b-high"},
	}); err != nil {
		t.Fatal(err)
	}
	view, err := c.Resolve("ns", in)
	if err != nil {
		t.Fatal(err)
	}
	if view.BranchID != "b-high" || view.Entries["k"] != "high" {
		t.Fatalf("应按显式优先级命中首个匹配分支 b-high，得到 %+v", view)
	}

	// 高优先级规则带 weight=0 的百分比桶（永不命中）→ 应回落至下一条匹配规则
	if err := c.SetRules([]Rule{
		{ID: "r-high-pct", Priority: 1, Enabled: true,
			Match:    []Predicate{{Key: "env", Op: OpEq, Value: "prod"}},
			Percent:  &PercentRule{Salt: "s", Weight: 0},
			BranchID: "b-high"},
		{ID: "r-low", Priority: 10, Enabled: true, Match: []Predicate{{Key: "env", Op: OpEq, Value: "prod"}}, BranchID: "b-low"},
	}); err != nil {
		t.Fatal(err)
	}
	view, err = c.Resolve("ns", in)
	if err != nil {
		t.Fatal(err)
	}
	if view.BranchID != "b-low" || view.Entries["k"] != "low" {
		t.Fatalf("百分比未命中应继续求值后续规则，得到 %+v", view)
	}

	// 同优先级按注册顺序稳定命中先注册者
	if err := c.SetRules([]Rule{
		{ID: "r-a", Priority: 5, Enabled: true, Match: []Predicate{{Key: "env", Op: OpEq, Value: "prod"}}, BranchID: "b-high"},
		{ID: "r-b", Priority: 5, Enabled: true, Match: []Predicate{{Key: "env", Op: OpEq, Value: "prod"}}, BranchID: "b-low"},
	}); err != nil {
		t.Fatal(err)
	}
	view, _ = c.Resolve("ns", in)
	if view.BranchID != "b-high" {
		t.Fatalf("同优先级应按注册顺序命中首条，得到 %s", view.BranchID)
	}
}

func TestPercentRuleDeterministicSplitAcrossInstances(t *testing.T) {
	c := NewCenter("shop")
	if err := c.CreateNamespace("ns"); err != nil {
		t.Fatal(err)
	}
	mustNoErr(t, c.PutApp("ns", "seed", "base")) // 初始主干 Release
	if err := c.UpsertBranch(&CanaryBranch{ID: "canary", Namespaces: map[string]map[string]Entry{
		"ns": {"flag": ValueEntry("on")},
	}}); err != nil {
		t.Fatal(err)
	}
	if err := c.UpsertRule(&Rule{
		ID: "pct", Priority: 1, Enabled: true,
		Percent:  &PercentRule{Salt: "salt-2026", Weight: 3000}, // 30%
		BranchID: "canary",
	}); err != nil {
		t.Fatal(err)
	}

	hits := 0
	const n = 20000
	for i := 0; i < n; i++ {
		in := Instance{InstanceID: "uid-" + itoa(i)}
		view, err := c.Resolve("ns", in)
		if err != nil {
			t.Fatal(err)
		}
		if view.Matched {
			hits++
			if view.Entries["flag"] != "on" {
				t.Fatal("命中分支应携带灰度键值")
			}
		} else if view.Entries["flag"] != "" {
			t.Fatal("未命中实例不应看到灰度键")
		}
		// 稳定性：再次解析结果一致
		again, _ := c.Resolve("ns", in)
		if again.ReleaseID != view.ReleaseID {
			t.Fatal("同一实例重复解析的有效版本必须稳定")
		}
	}
	ratio := float64(hits) / n
	if ratio < 0.27 || ratio > 0.33 {
		t.Fatalf("30%% 确定性分流实际比例 %.4f (%d/%d) 超出容差", ratio, hits, n)
	}
}
