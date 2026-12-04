package configcenter

import (
	"errors"
	"testing"
)

// buildTombstoneCenter 构造覆盖完整四级优先级与墓碑链路的场景：
//
//	a: public=pub -> cluster=cluster -> app=app -> branch=canary（逐级覆盖）
//	b: public=pub；cluster 墓碑屏蔽公共；app/branch 均不声明 => 最终消失
//	c: public=pub；app 墓碑屏蔽 => 最终消失
//	d: public=pub -> cluster=cluster；app 墓碑屏蔽两层 => 最终消失
//	e: app=app；branch 墓碑屏蔽应用私有 => 最终消失（仅灰度实例）
//	f: public=pub；branch 值覆盖 => 灰度实例为 canary，普通实例为 pub
//	g: cluster=cluster；branch 墓碑屏蔽集群层 => 灰度实例消失，普通实例 cluster
func buildTombstoneCenter(t *testing.T) (*Center, Instance, Instance) {
	t.Helper()
	c := NewCenter("shop")
	if err := c.CreateNamespace("app"); err != nil {
		t.Fatal(err)
	}
	mustNoErr(t, c.PutPublic("app", "a", "pub"))
	mustNoErr(t, c.PutPublic("app", "b", "pub"))
	mustNoErr(t, c.PutPublic("app", "c", "pub"))
	mustNoErr(t, c.PutPublic("app", "d", "pub"))
	mustNoErr(t, c.PutPublic("app", "f", "pub"))

	mustNoErr(t, c.PutCluster("app", "prod", "a", "cluster"))
	mustNoErr(t, c.TombstoneCluster("app", "prod", "b"))
	mustNoErr(t, c.PutCluster("app", "prod", "d", "cluster"))
	mustNoErr(t, c.PutCluster("app", "prod", "g", "cluster"))

	mustNoErr(t, c.PutApp("app", "a", "app"))
	mustNoErr(t, c.PutApp("app", "e", "app"))
	mustNoErr(t, c.TombstoneApp("app", "c"))
	mustNoErr(t, c.TombstoneApp("app", "d"))

	branch := &CanaryBranch{
		ID: "canary-branch",
		Namespaces: map[string]map[string]Entry{
			"app": {
				"a": {Value: "canary"},
				"e": {Tombstone: true},
				"f": {Value: "canary"},
				"g": {Tombstone: true},
			},
		},
	}
	if err := c.UpsertBranch(branch); err != nil {
		t.Fatal(err)
	}
	if err := c.UpsertRule(&Rule{
		ID:       "only-gray",
		Priority: 1,
		Enabled:  true,
		Match:    []Predicate{{Key: "env", Op: OpEq, Value: "gray"}},
		BranchID: "canary-branch",
	}); err != nil {
		t.Fatal(err)
	}

	gray := Instance{AppID: "shop", InstanceID: "gray-1", Env: "gray", Cluster: "prod", Version: "2.0.0"}
	normal := Instance{AppID: "shop", InstanceID: "normal-1", Env: "prod", Cluster: "prod", Version: "1.0.0"}
	return c, gray, normal
}

func mustNoErr(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
}

func mapsEqual(a, b map[string]string) bool {
	if len(a) != len(b) {
		return false
	}
	for key, value := range a {
		if b[key] != value {
			return false
		}
	}
	return true
}

func TestLayeredMergeAndTombstoneMasking(t *testing.T) {
	c, gray, normal := buildTombstoneCenter(t)

	grayView, err := c.Resolve("app", gray)
	if err != nil {
		t.Fatal(err)
	}
	wantGray := map[string]string{
		"a": "canary", // 四级严格优先级，灰度分支最高
		"f": "canary", // 灰度覆盖公共
	}
	if !mapsEqual(grayView.Entries, wantGray) {
		t.Errorf("灰度实例合成结果不符:\n got=%v\nwant=%v", grayView.Entries, wantGray)
	}
	if !grayView.Matched || grayView.BranchID != "canary-branch" {
		t.Errorf("灰度实例应命中分支，view=%+v", grayView)
	}
	for _, banned := range []string{"b", "c", "d", "e", "g"} {
		if _, ok := grayView.Entries[banned]; ok {
			t.Errorf("墓碑屏蔽键 %s 不应出现在最终视图: %v", banned, grayView.Entries)
		}
	}

	normalView, err := c.Resolve("app", normal)
	if err != nil {
		t.Fatal(err)
	}
	wantNormal := map[string]string{
		"a": "app",     // 应用私有高于集群/公共
		"e": "app",     // 无灰度墓碑时应用私有保留
		"f": "pub",     // 公共键未被高层声明，继承
		"g": "cluster", // 集群默认保留
	}
	if !mapsEqual(normalView.Entries, wantNormal) {
		t.Errorf("普通实例合成结果不符:\n got=%v\nwant=%v", normalView.Entries, wantNormal)
	}
	if normalView.Matched {
		t.Error("普通实例不应命中灰度分支")
	}
	for _, banned := range []string{"b", "c", "d"} {
		if _, ok := normalView.Entries[banned]; ok {
			t.Errorf("高层墓碑键 %s 应屏蔽底层继承，却出现: %v", banned, normalView.Entries)
		}
	}
}

func TestLowerLayerUpdatesNeverOverrideHigherDeclaredKeys(t *testing.T) {
	c := NewCenter("app")
	if err := c.CreateNamespace("ns"); err != nil {
		t.Fatal(err)
	}
	mustNoErr(t, c.PutPublic("ns", "key", "public-v1"))
	mustNoErr(t, c.PutCluster("ns", "default", "key", "cluster-v1"))
	mustNoErr(t, c.PutApp("ns", "key", "app-v1"))

	in := Instance{InstanceID: "i1", Cluster: "default"}
	view, err := c.Resolve("ns", in)
	if err != nil {
		t.Fatal(err)
	}
	if view.Entries["key"] != "app-v1" {
		t.Fatalf("高层声明后应为 app-v1，得到 %q", view.Entries["key"])
	}

	// 底层反复修改，绝不允许覆盖高层已声明的同名键
	mustNoErr(t, c.PutPublic("ns", "key", "public-v2"))
	mustNoErr(t, c.PutPublic("ns", "key", "public-v3"))
	mustNoErr(t, c.PutCluster("ns", "default", "key", "cluster-v2"))
	mustNoErr(t, c.PutCluster("ns", "default", "key", "cluster-v3"))

	view, err = c.Resolve("ns", in)
	if err != nil {
		t.Fatal(err)
	}
	if view.Entries["key"] != "app-v1" {
		t.Fatalf("底层修改后高层键被覆盖: got=%q want=app-v1", view.Entries["key"])
	}

	// 高层自身更新后才生效
	mustNoErr(t, c.PutApp("ns", "key", "app-v2"))
	view, _ = c.Resolve("ns", in)
	if view.Entries["key"] != "app-v2" {
		t.Fatalf("应用层更新应生效，得到 %q", view.Entries["key"])
	}
}

func TestTombstoneAtEachLayerMasksLowerChain(t *testing.T) {
	c := NewCenter("app")
	if err := c.CreateNamespace("ns"); err != nil {
		t.Fatal(err)
	}
	mustNoErr(t, c.PutPublic("ns", "p", "v"))
	mustNoErr(t, c.PutPublic("ns", "pc", "v"))
	mustNoErr(t, c.PutPublic("ns", "pca", "v"))

	// 集群层墓碑屏蔽公共
	mustNoErr(t, c.TombstoneCluster("ns", "c1", "pc"))
	// 应用层墓碑屏蔽公共与集群
	mustNoErr(t, c.TombstoneApp("ns", "pca"))

	if err := c.UpsertBranch(&CanaryBranch{ID: "b", Namespaces: map[string]map[string]Entry{
		"ns": {"p": {Tombstone: true}}, // 灰度墓碑屏蔽整个主干链
	}}); err != nil {
		t.Fatal(err)
	}
	if err := c.UpsertRule(&Rule{ID: "r", Enabled: true, Match: []Predicate{{Key: "env", Op: OpEq, Value: "g"}}, BranchID: "b"}); err != nil {
		t.Fatal(err)
	}

	// 无集群标签实例：p 仅公共存在
	plain, err := c.Resolve("ns", Instance{InstanceID: "x"})
	if err != nil {
		t.Fatal(err)
	}
	if plain.Entries["p"] != "v" {
		t.Errorf("无集群层时公共 p 应保留，got=%q", plain.Entries["p"])
	}

	// c1 集群普通实例：pc 被集群墓碑屏蔽；pca 被应用墓碑屏蔽
	clusterView, err := c.Resolve("ns", Instance{InstanceID: "y", Cluster: "c1"})
	if err != nil {
		t.Fatal(err)
	}
	if clusterView.Entries["p"] != "v" {
		t.Errorf("集群实例公共 p 应保留，got=%q", clusterView.Entries["p"])
	}
	if _, ok := clusterView.Entries["pc"]; ok {
		t.Error("集群层显式墓碑必须屏蔽公共同名键")
	}
	if _, ok := clusterView.Entries["pca"]; ok {
		t.Error("应用层显式墓碑必须屏蔽底层同名键")
	}

	// 灰度实例：灰度墓碑屏蔽 p
	grayView, err := c.Resolve("ns", Instance{InstanceID: "z", Env: "g", Cluster: "c1"})
	if err != nil {
		t.Fatal(err)
	}
	if _, ok := grayView.Entries["p"]; ok {
		t.Error("灰度分支墓碑必须屏蔽公共/集群/应用链中的同名键")
	}
	_, pcOK := grayView.Entries["pc"]
	_, pcaOK := grayView.Entries["pca"]
	if pcOK || pcaOK {
		t.Error("低层墓碑效果在灰度叠加后仍须保持")
	}
}

func TestResolveUnknownNamespaceAndValidation(t *testing.T) {
	c := NewCenter("app")
	if _, err := c.Resolve("missing", Instance{}); !errors.Is(err, ErrNamespaceNotFound) {
		t.Fatalf("未知命名空间应返回 ErrNamespaceNotFound，got %v", err)
	}
	if err := c.CreateNamespace("bad/id"); !errors.Is(err, ErrInvalidID) {
		t.Fatalf("非法 ID 应返回 ErrInvalidID，got %v", err)
	}
	if err := c.CreateNamespace("ns"); err != nil {
		t.Fatal(err)
	}
	if err := c.CreateNamespace("ns"); !errors.Is(err, ErrNamespaceExists) {
		t.Fatalf("重复创建应返回 ErrNamespaceExists，got %v", err)
	}
	if err := c.SetEntry("ns", LayerCanary, "", "k", ValueEntry("v")); err == nil {
		t.Fatal("禁止直接写灰度层")
	}
	if err := c.SetEntry("ns", LayerApp, "", "", ValueEntry("v")); !errors.Is(err, ErrEmptyKey) {
		t.Fatalf("空键应返回 ErrEmptyKey，got %v", err)
	}
}
