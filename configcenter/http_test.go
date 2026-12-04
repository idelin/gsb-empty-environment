package configcenter_test

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"testing"
	"time"

	"prescreen.local/ps-686c52b4ee/configcenter"
)

type httpPollOutcome struct {
	status int
	resp   configcenter.PollResponse
	err    error
}

// runLongPollHandler 直接通过 httptest.ResponseRecorder 调用 Handler，
// 无需监听真实端口（沙箱可能禁止 socket listen），同时完整覆盖
// JSON 编解码、路由与 Center.Poll 的集成路径。
func runLongPollHandler(h http.Handler, payload map[string]any) <-chan httpPollOutcome {
	ch := make(chan httpPollOutcome, 1)
	go func() {
		body, _ := json.Marshal(payload)
		req := httptest.NewRequest(http.MethodPost, "/v1/longpoll", bytes.NewReader(body))
		req.Header.Set("Content-Type", "application/json")
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, req)
		var out configcenter.PollResponse
		_ = json.Unmarshal(rec.Body.Bytes(), &out)
		ch <- httpPollOutcome{status: rec.Code, resp: out}
	}()
	return ch
}

func TestHTTPLongPollPreciseWakeAndConfigFetch(t *testing.T) {
	center := configcenter.NewCenter("shop")
	if err := center.CreateNamespace("app"); err != nil {
		t.Fatal(err)
	}
	if err := center.PutApp("app", "k", "base"); err != nil {
		t.Fatal(err)
	}
	if err := center.UpsertBranch(&configcenter.CanaryBranch{
		ID:         "b",
		Namespaces: map[string]map[string]configcenter.Entry{"app": {"k": configcenter.ValueEntry("canary")}},
	}); err != nil {
		t.Fatal(err)
	}
	handler := configcenter.NewHandler(center)

	// 健康检查
	healthReq := httptest.NewRequest(http.MethodGet, "/healthz", nil)
	healthRec := httptest.NewRecorder()
	handler.ServeHTTP(healthRec, healthReq)
	if healthRec.Code != http.StatusOK {
		t.Fatalf("healthz 状态码 %d", healthRec.Code)
	}

	// 配置查询接口：规则上线前普通视图
	cfgReq := httptest.NewRequest(http.MethodGet, "/v1/config?namespace=app&instanceId=g1&env=gray", nil)
	cfgRec := httptest.NewRecorder()
	handler.ServeHTTP(cfgRec, cfgReq)
	if cfgRec.Code != http.StatusOK {
		t.Fatalf("config 状态码 %d body=%s", cfgRec.Code, cfgRec.Body.String())
	}
	var view configcenter.View
	if err := json.Unmarshal(cfgRec.Body.Bytes(), &view); err != nil {
		t.Fatal(err)
	}
	if view.ReleaseID != "rel-1" || view.Entries["k"] != "base" {
		t.Fatalf("规则前视图不符: %+v", view)
	}

	// 两个 HTTP 长轮询客户端：gray 将命中规则，plain 不命中
	grayReq := map[string]any{
		"instance":  map[string]any{"appId": "shop", "instanceId": "http-gray", "env": "gray"},
		"vector":    map[string]string{"app": "rel-1"},
		"timeoutMs": 800,
	}
	plainReq := map[string]any{
		"instance":  map[string]any{"appId": "shop", "instanceId": "http-plain", "env": "prod"},
		"vector":    map[string]string{"app": "rel-1"},
		"timeoutMs": 800,
	}
	grayCh := runLongPollHandler(handler, grayReq)
	plainCh := runLongPollHandler(handler, plainReq)

	deadline := time.Now().Add(2 * time.Second)
	for center.WaitingCount() < 2 && time.Now().Before(deadline) {
		time.Sleep(5 * time.Millisecond)
	}
	if center.WaitingCount() != 2 {
		t.Fatalf("HTTP 长轮询注册数应为 2，got %d", center.WaitingCount())
	}

	if err := center.UpsertRule(&configcenter.Rule{
		ID:       "r",
		Priority: 1,
		Enabled:  true,
		Match:    []configcenter.Predicate{{Key: "env", Op: configcenter.OpEq, Value: "gray"}},
		BranchID: "b",
	}); err != nil {
		t.Fatal(err)
	}

	select {
	case outcome := <-grayCh:
		if outcome.err != nil {
			t.Fatalf("gray HTTP 轮询错误: %v", outcome.err)
		}
		if outcome.status != http.StatusOK || outcome.resp.TimedOut {
			t.Fatalf("gray 应被唤醒: status=%d resp=%+v", outcome.status, outcome.resp)
		}
		change := outcome.resp.Changes["app"]
		if change.ReleaseID != "rel-1|b:1" || change.Entries["k"] != "canary" {
			t.Fatalf("gray HTTP 差量不符: %+v", change)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("gray HTTP 长轮询未在预期时间唤醒")
	}

	select {
	case outcome := <-plainCh:
		if outcome.err != nil {
			t.Fatalf("plain HTTP 轮询错误: %v", outcome.err)
		}
		if outcome.status != http.StatusOK || !outcome.resp.TimedOut {
			t.Fatalf("plain 应超时无变化: status=%d resp=%+v", outcome.status, outcome.resp)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("plain HTTP 长轮询未按超时返回")
	}

	// 规则上线后配置查询接口返回灰度合成视图
	grayCfgReq := httptest.NewRequest(http.MethodGet, "/v1/config?namespace=app&instanceId=g2&env=gray", nil)
	grayCfgRec := httptest.NewRecorder()
	handler.ServeHTTP(grayCfgRec, grayCfgReq)
	if err := json.Unmarshal(grayCfgRec.Body.Bytes(), &view); err != nil {
		t.Fatal(err)
	}
	if !view.Matched || view.ReleaseID != "rel-1|b:1" || view.Entries["k"] != "canary" {
		t.Fatalf("HTTP 配置查询灰度视图不符: %+v", view)
	}

	// 非法请求体返回 400
	badReq := httptest.NewRequest(http.MethodPost, "/v1/longpoll", bytes.NewReader([]byte("{not-json")))
	badRec := httptest.NewRecorder()
	handler.ServeHTTP(badRec, badReq)
	if badRec.Code != http.StatusBadRequest {
		t.Fatalf("非法 JSON 应 400，got %d", badRec.Code)
	}

	// 未知路径 404
	notFoundReq := httptest.NewRequest(http.MethodGet, "/nope", nil)
	notFoundRec := httptest.NewRecorder()
	handler.ServeHTTP(notFoundRec, notFoundReq)
	if notFoundRec.Code != http.StatusNotFound {
		t.Fatalf("未知路径应 404，got %d", notFoundRec.Code)
	}
}
