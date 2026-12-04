package configcenter

import (
	"encoding/json"
	"net/http"
	"time"
)

// Handler 是 Center 的标准库 HTTP 适配，可嵌入任意 net/http 服务：
//
//	mux := http.NewServeMux()
//	configcenter.NewHandler(center).Register(mux)
//
// 提供：
//   - GET  /healthz                 健康检查
//   - GET  /v1/config?namespace=..    合成视图查询（标签走 query）
//   - POST /v1/longpoll             长轮询（JSON 请求/响应）
type Handler struct {
	Center      *Center
	PollTimeout time.Duration // 服务端允许的最长挂起；<=0 时用客户端值或默认 30s
}

// NewHandler 创建 HTTP 处理器。
func NewHandler(center *Center) *Handler {
	return &Handler{Center: center}
}

// ServeHTTP 实现 http.Handler。
func (h *Handler) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	switch {
	case r.URL.Path == "/healthz":
		writeJSON(w, http.StatusOK, map[string]string{"status": "ok"})
	case r.URL.Path == "/v1/config" && r.Method == http.MethodGet:
		h.handleConfig(w, r)
	case r.URL.Path == "/v1/longpoll" && r.Method == http.MethodPost:
		h.handleLongPoll(w, r)
	default:
		w.Header().Set("Content-Type", "application/json")
		w.WriteHeader(http.StatusNotFound)
		_, _ = w.Write([]byte(`{"error":"not found"}`))
	}
}

// Register 在 mux 上注册处理器为根路由。
func (h *Handler) Register(mux *http.ServeMux) {
	mux.Handle("/", h)
}

func (h *Handler) handleConfig(w http.ResponseWriter, r *http.Request) {
	query := r.URL.Query()
	namespace := query.Get("namespace")
	if namespace == "" {
		writeError(w, http.StatusBadRequest, "缺少 namespace 参数")
		return
	}
	instance := Instance{
		AppID:      query.Get("app"),
		InstanceID: query.Get("instanceId"),
		IP:         query.Get("ip"),
		Env:        query.Get("env"),
		Region:     query.Get("region"),
		Cluster:    query.Get("cluster"),
		Version:    query.Get("version"),
	}
	view, err := h.Center.Resolve(namespace, instance)
	if err != nil {
		writeError(w, http.StatusNotFound, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, view)
}

type longPollRequest struct {
	Instance  Instance          `json:"instance"`
	Vector    map[string]string `json:"vector"`
	TimeoutMS int64             `json:"timeoutMs"`
}

func (h *Handler) handleLongPoll(w http.ResponseWriter, r *http.Request) {
	var request longPollRequest
	decoder := json.NewDecoder(r.Body)
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&request); err != nil {
		writeError(w, http.StatusBadRequest, "请求体不是合法 JSON: "+err.Error())
		return
	}
	if len(request.Vector) == 0 {
		writeError(w, http.StatusBadRequest, "vector 不能为空")
		return
	}
	timeout := time.Duration(request.TimeoutMS) * time.Millisecond
	if h.PollTimeout > 0 && (timeout <= 0 || timeout > h.PollTimeout) {
		timeout = h.PollTimeout
	}

	response, err := h.Center.Poll(r.Context(), PollRequest{
		Instance: request.Instance,
		Vector:   request.Vector,
		Timeout:  timeout,
	})
	if err != nil {
		// 客户端断开或请求取消：无需写响应。
		if r.Context().Err() != nil {
			return
		}
		writeError(w, http.StatusInternalServerError, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, response)
}

func writeJSON(w http.ResponseWriter, status int, payload any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	encoder := json.NewEncoder(w)
	encoder.SetIndent("", "  ")
	_ = encoder.Encode(payload)
}

func writeError(w http.ResponseWriter, status int, message string) {
	writeJSON(w, status, map[string]string{"error": message})
}
