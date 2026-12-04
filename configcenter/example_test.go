package configcenter_test

import (
	"fmt"
	"log"

	"prescreen.local/ps-686c52b4ee/configcenter"
)

// ExampleCenter_Resolve 演示四级分层合成、墓碑与灰度规则的端到端用法。
func ExampleCenter_Resolve() {
	center := configcenter.NewCenter("shop")
	if err := center.CreateNamespace("application"); err != nil {
		log.Fatal(err)
	}

	// 1) 公共 Namespace（最低优先级）
	if err := center.PutPublic("application", "greeting", "public"); err != nil {
		log.Fatal(err)
	}
	// 2) 集群默认覆盖
	if err := center.PutCluster("application", "prod", "greeting", "cluster"); err != nil {
		log.Fatal(err)
	}
	// 3) 应用私有覆盖
	if err := center.PutApp("application", "greeting", "app"); err != nil {
		log.Fatal(err)
	}
	// 4) 灰度分支（最高优先级），含新键与显式墓碑能力
	if err := center.UpsertBranch(&configcenter.CanaryBranch{
		ID: "canary-v2",
		Namespaces: map[string]map[string]configcenter.Entry{
			"application": {
				"greeting": {Value: "canary"},
				"new.ui":   {Value: "true"},
			},
		},
	}); err != nil {
		log.Fatal(err)
	}
	if err := center.UpsertRule(&configcenter.Rule{
		ID:       "gray-env",
		Priority: 1,
		Enabled:  true,
		Match:    []configcenter.Predicate{{Key: "env", Op: configcenter.OpEq, Value: "gray"}},
		BranchID: "canary-v2",
	}); err != nil {
		log.Fatal(err)
	}

	gray, err := center.Resolve("application", configcenter.Instance{
		InstanceID: "gray-1", Env: "gray", Cluster: "prod", Version: "2.0.0",
	})
	if err != nil {
		log.Fatal(err)
	}
	fmt.Println(gray.Entries["greeting"])
	fmt.Println(gray.Matched)
	fmt.Println(gray.Entries["new.ui"])

	prod, err := center.Resolve("application", configcenter.Instance{
		InstanceID: "prod-1", Env: "prod", Cluster: "prod", Version: "1.0.0",
	})
	if err != nil {
		log.Fatal(err)
	}
	fmt.Println(prod.Entries["greeting"])

	// Output:
	// canary
	// true
	// true
	// app
}
