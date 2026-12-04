// Command configcenter 是 configcenter 引擎的最小可运行嵌入示例：
// 装配公共/集群/应用三层配置、一条带语义版本条件的灰度规则与灰度分支，
// 并通过标准库 net/http 暴露合成查询与长轮询接口。
//
// 运行：
//
//	go run ./cmd/configcenter
//
// 长轮询示例：
//
//	curl -s -X POST http://127.0.0.1:8080/v1/longpoll \
//	  -H 'Content-Type: application/json' \
//	  -d '{"instance":{"instanceId":"g1","env":"gray","version":"2.1.0"},
//	     "vector":{"application":"rel-3"},"timeoutMs":30000}'
package main

import (
	"log"
	"net/http"
	"time"

	"prescreen.local/ps-686c52b4ee/configcenter"
)

func main() {
	center := configcenter.NewCenter("shop")
	must(center.CreateNamespace("application"))
	must(center.PutPublic("application", "feature.theme", "light"))
	must(center.PutCluster("application", "prod", "db.host", "cluster-db:5432"))
	must(center.PutApp("application", "db.host", "app-db:3306"))
	must(center.UpsertBranch(&configcenter.CanaryBranch{
		ID: "canary-v2",
		Namespaces: map[string]map[string]configcenter.Entry{
			"application": {
				"feature.theme": {Value: "dark"},
				"feature.newUI": {Value: "true"},
			},
		},
	}))
	must(center.UpsertRule(&configcenter.Rule{
		ID:       "gray-env-version",
		Priority: 1,
		Enabled:  true,
		Match: []configcenter.Predicate{
			{Key: "env", Op: configcenter.OpEq, Value: "gray"},
			{Key: "version", Op: configcenter.OpSemVer, Value: ">=2.0.0"},
		},
		BranchID: "canary-v2",
	}))

	handler := configcenter.NewHandler(center)
	handler.PollTimeout = 60 * time.Second
	mux := http.NewServeMux()
	handler.Register(mux)

	addr := ":8080"
	log.Printf("configcenter 示例服务监听 %s（GET /v1/config?namespace=application&env=gray&version=2.1.0）", addr)
	log.Fatal(http.ListenAndServe(addr, mux))
}

func must(err error) {
	if err != nil {
		log.Fatal(err)
	}
}
