package gatewayapi_test

import (
	"errors"
	"math/rand"
	"net/http"
	"net/http/httptest"
	"reflect"
	"testing"

	"prescreen.local/ps-c93505fb53/gatewayapi"
)

func TestChooseWeightedZeroExcludedAndDistribution(t *testing.T) {
	backends := []gatewayapi.ResolvedBackend{
		{Target: gatewayapi.NamespacedName{Name: "zero"}, Weight: 0},
		{Target: gatewayapi.NamespacedName{Name: "one"}, Weight: 1},
		{Target: gatewayapi.NamespacedName{Name: "three"}, Weight: 3},
	}

	rng := rand.New(rand.NewSource(20261205))
	counts := make(map[string]int)
	for i := 0; i < 4000; i++ {
		selected, err := gatewayapi.ChooseWeighted(backends, rng)
		if err != nil {
			t.Fatalf("ChooseWeighted returned error: %v", err)
		}
		counts[selected.Target.Name]++
	}

	if counts["zero"] != 0 {
		t.Fatalf("weight-zero backend selected %d times", counts["zero"])
	}
	if counts["one"] < 700 || counts["one"] > 1300 {
		t.Fatalf("weight-one count=%d, expected near 1000", counts["one"])
	}
	if counts["three"] < 2700 || counts["three"] > 3300 {
		t.Fatalf("weight-three count=%d, expected near 3000", counts["three"])
	}

	if _, err := gatewayapi.ChooseWeighted([]gatewayapi.ResolvedBackend{{Weight: 0}, {Weight: 0}}, nil); !errors.Is(err, gatewayapi.ErrNoWeightedBackend) {
		t.Fatalf("all-zero error=%v, want ErrNoWeightedBackend", err)
	}
}

func TestRouterAllWeightsZeroReturns500(t *testing.T) {
	router := routerForRule(t, gatewayapi.RouteRule{
		BackendRefs: []gatewayapi.BackendRef{{Name: "zero", Weight: gatewayapi.WeightPtr(0)}},
	})
	decision := router.Route(baseRequest("/"))
	if decision.StatusCode != http.StatusInternalServerError || decision.Reason != gatewayapi.ReasonAllWeightsZero {
		t.Fatalf("decision=%+v, want 500/%s", decision, gatewayapi.ReasonAllWeightsZero)
	}
}

func TestRouterZeroWeightDoesNotReceiveTraffic(t *testing.T) {
	router := routerForRule(t, gatewayapi.RouteRule{
		BackendRefs: []gatewayapi.BackendRef{
			{Name: "disabled", Weight: gatewayapi.WeightPtr(0)},
			{Name: "enabled", Weight: gatewayapi.WeightPtr(10)},
		},
	})
	for i := 0; i < 20; i++ {
		decision := router.Route(baseRequest("/"))
		if decision.StatusCode != 0 || decision.SelectedBackend == nil || decision.SelectedBackend.Target.Name != "enabled" {
			t.Fatalf("iteration %d decision=%+v", i, decision)
		}
	}
}

func TestURLRewritePrefixAndRequestHeaderModifier(t *testing.T) {
	rule := gatewayapi.RouteRule{
		Matches: []gatewayapi.HTTPRouteMatch{{
			Path:    &gatewayapi.PathMatch{Type: gatewayapi.PathPrefix, Value: "/v2"},
			Method:  http.MethodGet,
			Headers: []gatewayapi.HeaderMatch{{Name: "X-Test", Value: "yes"}},
		}},
		Filters: []gatewayapi.RouteFilter{
			{
				Type: gatewayapi.FilterURLRewrite,
				URLRewrite: &gatewayapi.URLRewriteFilter{
					Path: &gatewayapi.URLRewritePath{
						Type:               gatewayapi.RewritePrefixMatch,
						ReplacePrefixMatch: "/api",
					},
				},
			},
			{
				Type: gatewayapi.FilterRequestHeaderModifier,
				RequestHeaderModifier: &gatewayapi.HeaderModifierFilter{
					Set:    []gatewayapi.HTTPHeader{{Name: "X-Set", Value: "new"}},
					Add:    []gatewayapi.HTTPHeader{{Name: "X-Add", Value: "b"}},
					Remove: []string{"x-remove"},
				},
			},
		},
		BackendRefs: []gatewayapi.BackendRef{{Name: "backend"}},
	}
	router := routerForRule(t, rule)

	originalHeaders := http.Header{
		"x-test":   []string{"yes"},
		"X-Set":    []string{"old"},
		"X-Add":    []string{"a"},
		"x-remove": []string{"gone"},
	}
	request := headerRequest("/v2/users", http.MethodGet, "example.com", originalHeaders)
	request.RawQuery = "q=keep"
	decision := router.Route(request)

	if !decision.Matched || decision.StatusCode != 0 {
		t.Fatalf("decision=%+v", decision)
	}
	if decision.Request.Path != "/api/users" {
		t.Fatalf("rewritten path=%q, want /api/users", decision.Request.Path)
	}
	if decision.Request.RawQuery != "q=keep" {
		t.Fatalf("query=%q should be preserved", decision.Request.RawQuery)
	}
	if got := decision.Request.Headers.Get("X-Set"); got != "new" {
		t.Fatalf("X-Set=%q, want new", got)
	}
	if got := decision.Request.Headers.Values("X-Add"); !reflect.DeepEqual(got, []string{"a", "b"}) {
		t.Fatalf("X-Add values=%v, want [a b]", got)
	}
	if got := decision.Request.Headers.Get("X-Remove"); got != "" {
		t.Fatalf("X-Remove=%q should be removed", got)
	}
	if originalHeaders.Get("X-Set") != "old" {
		t.Fatal("router must not mutate caller request headers")
	}
	if decision.SelectedBackend.Target.Name != "backend" {
		t.Fatalf("backend=%s", decision.SelectedBackend.Target)
	}
}

func TestURLRewriteFullPathAndHost(t *testing.T) {
	fullPathRouter := routerForRule(t, gatewayapi.RouteRule{
		Matches: []gatewayapi.HTTPRouteMatch{pathMatch(gatewayapi.PathPrefix, "/old")},
		Filters: []gatewayapi.RouteFilter{{
			Type: gatewayapi.FilterURLRewrite,
			URLRewrite: &gatewayapi.URLRewriteFilter{
				Path: &gatewayapi.URLRewritePath{Type: gatewayapi.RewriteFullPath, ReplaceFullPath: "/new/full"},
			},
		}},
		BackendRefs: []gatewayapi.BackendRef{{Name: "backend"}},
	})
	decision := fullPathRouter.Route(baseRequest("/old/anything"))
	if decision.Request.Path != "/new/full" {
		t.Fatalf("full rewrite path=%q", decision.Request.Path)
	}

	hostRouter := routerForRule(t, gatewayapi.RouteRule{
		Matches: []gatewayapi.HTTPRouteMatch{pathMatch(gatewayapi.PathPrefix, "/")},
		Filters: []gatewayapi.RouteFilter{{
			Type:       gatewayapi.FilterURLRewrite,
			URLRewrite: &gatewayapi.URLRewriteFilter{Hostname: "rewritten.example.com"},
		}},
		BackendRefs: []gatewayapi.BackendRef{{Name: "backend"}},
	})
	hostDecision := hostRouter.Route(baseRequest("/"))
	if hostDecision.Request.Host != "rewritten.example.com" {
		t.Fatalf("rewritten host=%q", hostDecision.Request.Host)
	}
}

func TestUnsupportedFilterReturns500(t *testing.T) {
	router := routerForRule(t, gatewayapi.RouteRule{
		Matches:     []gatewayapi.HTTPRouteMatch{pathMatch(gatewayapi.PathPrefix, "/")},
		Filters:     []gatewayapi.RouteFilter{{Type: "UnknownFilter"}},
		BackendRefs: []gatewayapi.BackendRef{{Name: "backend"}},
	})
	decision := router.Route(baseRequest("/"))
	if decision.StatusCode != http.StatusInternalServerError || decision.Reason != "InvalidFilter" {
		t.Fatalf("decision=%+v, want InvalidFilter 500", decision)
	}
}

func TestRequestFromHTTPAndWriteDecision(t *testing.T) {
	httpRequest := httptest.NewRequest(http.MethodGet, "http://api.example.com/v2/users?team=core", nil)
	httpRequest.Header.Set("X-Test", "yes")

	request := gatewayapi.RequestFromHTTP(httpRequest)
	if request.Protocol != gatewayapi.ProtocolHTTP {
		t.Fatalf("protocol=%q", request.Protocol)
	}
	if request.Host != "api.example.com" || request.Path != "/v2/users" || request.RawQuery != "team=core" {
		t.Fatalf("converted request=%+v", request)
	}
	if request.Headers.Get("X-Test") != "yes" {
		t.Fatalf("headers not copied: %v", request.Headers)
	}

	recorder := httptest.NewRecorder()
	decision := gatewayapi.Decision{
		Matched:         true,
		StatusCode:      http.StatusInternalServerError,
		Route:           gatewayapi.NamespacedName{Namespace: "default", Name: "route"},
		ResolvedRefsOK:  false,
		SelectedBackend: &gatewayapi.ResolvedBackend{Target: gatewayapi.NamespacedName{Namespace: "payments", Name: "pay"}},
	}
	gatewayapi.WriteDecision(recorder, decision)
	if recorder.Code != http.StatusInternalServerError {
		t.Fatalf("status=%d, want 500", recorder.Code)
	}
	if got := recorder.Header().Get("X-Gateway-API-Route"); got != "default/route" {
		t.Fatalf("route header=%q", got)
	}
	if got := recorder.Header().Get("X-Gateway-API-Backend"); got != "payments/pay" {
		t.Fatalf("backend header=%q", got)
	}
	if got := recorder.Header().Get("X-Gateway-API-Resolved-Refs"); got != "False" {
		t.Fatalf("resolved refs header=%q", got)
	}
}
