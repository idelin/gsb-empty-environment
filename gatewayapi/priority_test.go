package gatewayapi_test

import (
	"net/http"
	"testing"
	"time"

	"prescreen.local/ps-c93505fb53/gatewayapi"
)

type priorityRouteSpec struct {
	name      string
	namespace string
	createdAt time.Time
	hosts     []string
	match     gatewayapi.HTTPRouteMatch
	backend   string
}

func priorityRouter(t *testing.T, specs ...priorityRouteSpec) *gatewayapi.Router {
	t.Helper()
	routes := make([]gatewayapi.HTTPRoute, 0, len(specs))
	for _, spec := range specs {
		namespace := spec.namespace
		if namespace == "" {
			namespace = "default"
		}
		backend := spec.backend
		if backend == "" {
			backend = spec.name
		}
		createdAt := spec.createdAt
		if createdAt.IsZero() {
			createdAt = testDate(2024, 1, 1)
		}
		routes = append(routes, gatewayapi.HTTPRoute{
			ObjectMeta: gatewayapi.ObjectMeta{
				Namespace: namespace,
				Name:      spec.name,
				CreatedAt: createdAt,
			},
			Spec: gatewayapi.HTTPRouteSpec{
				ParentRefs: []gatewayapi.ParentRef{{Name: "gateway", Namespace: "default"}},
				Hostnames:  spec.hosts,
				Rules: []gatewayapi.RouteRule{{
					Matches:     []gatewayapi.HTTPRouteMatch{spec.match},
					BackendRefs: []gatewayapi.BackendRef{{Name: backend, Namespace: namespace}},
				}},
			},
		})
	}

	store := gatewayapi.Store{
		GatewayClasses: testGatewayClass(),
		Gateways: []gatewayapi.Gateway{
			testGateway("default", testListener("http", "", 80, gatewayapi.ProtocolHTTP, allNamespacesRoutes())),
		},
		HTTPRoutes: routes,
	}
	return gatewayapi.NewRouter(gatewayapi.Compile(store))
}

func pathMatch(matchType, value string) gatewayapi.HTTPRouteMatch {
	return gatewayapi.HTTPRouteMatch{Path: &gatewayapi.PathMatch{Type: matchType, Value: value}}
}

func selectedBackendName(t *testing.T, router *gatewayapi.Router, request gatewayapi.Request) string {
	t.Helper()
	decision := router.Route(request)
	if !decision.Matched || decision.StatusCode != 0 || decision.SelectedBackend == nil {
		t.Fatalf("expected routed decision, got %+v", decision)
	}
	return decision.SelectedBackend.Target.Name
}

func TestPriorityHostnamePrecision(t *testing.T) {
	router := priorityRouter(t,
		priorityRouteSpec{name: "short-wild", createdAt: testDate(2024, 1, 1), hosts: []string{"*.example.com"}, match: pathMatch(gatewayapi.PathPrefix, "/"), backend: "short-wild"},
		priorityRouteSpec{name: "long-wild", createdAt: testDate(2024, 1, 2), hosts: []string{"*.api.example.com"}, match: pathMatch(gatewayapi.PathPrefix, "/"), backend: "long-wild"},
		priorityRouteSpec{name: "exact", createdAt: testDate(2025, 1, 1), hosts: []string{"api.example.com"}, match: pathMatch(gatewayapi.PathPrefix, "/"), backend: "exact"},
	)

	tests := []struct {
		host string
		want string
	}{
		{host: "api.example.com", want: "exact"},
		{host: "x.api.example.com", want: "long-wild"},
		{host: "web.example.com", want: "short-wild"},
	}
	for _, tt := range tests {
		request := headerRequest("/", http.MethodGet, tt.host, http.Header{})
		if got := selectedBackendName(t, router, request); got != tt.want {
			t.Fatalf("host %s selected %q, want %q", tt.host, got, tt.want)
		}
	}

	decision := router.Route(headerRequest("/", http.MethodGet, "a.b.example.com", http.Header{}))
	if decision.Matched || decision.StatusCode != http.StatusNotFound {
		t.Fatalf("multi-level host should not match strict wildcard routes: %+v", decision)
	}
}

func TestPriorityPathTypeLengthAndSegmentBoundary(t *testing.T) {
	router := priorityRouter(t,
		priorityRouteSpec{name: "prefix-v2", match: pathMatch(gatewayapi.PathPrefix, "/v2"), backend: "prefix-v2"},
		priorityRouteSpec{name: "exact-v2", match: pathMatch(gatewayapi.PathExact, "/v2"), backend: "exact-v2"},
		priorityRouteSpec{name: "prefix-v20", match: pathMatch(gatewayapi.PathPrefix, "/v20"), backend: "prefix-v20"},
		priorityRouteSpec{name: "long-prefix", match: pathMatch(gatewayapi.PathPrefix, "/v2/orders"), backend: "long-prefix"},
		priorityRouteSpec{name: "regex-v2", match: pathMatch(gatewayapi.PathRegularExp, "^/v2.*"), backend: "regex-v2"},
	)

	tests := []struct {
		path string
		want string
	}{
		{path: "/v2", want: "exact-v2"},
		{path: "/v20", want: "prefix-v20"},
		{path: "/v2/users", want: "prefix-v2"},
		{path: "/v2/orders", want: "long-prefix"},
		{path: "/v2/orders/123", want: "long-prefix"},
		{path: "/v2/anything", want: "prefix-v2"},
	}
	for _, tt := range tests {
		if got := selectedBackendName(t, router, baseRequest(tt.path)); got != tt.want {
			t.Fatalf("path %s selected %q, want %q", tt.path, got, tt.want)
		}
	}

	boundaryRouter := routerForRule(t, gatewayapi.RouteRule{
		Matches:     []gatewayapi.HTTPRouteMatch{pathMatch(gatewayapi.PathPrefix, "/v2")},
		BackendRefs: []gatewayapi.BackendRef{{Name: "v2"}},
	})
	if decision := boundaryRouter.Route(baseRequest("/v20")); decision.Matched || decision.StatusCode != http.StatusNotFound {
		t.Fatalf("/v2 prefix must not match /v20: %+v", decision)
	}
	if got := selectedBackendName(t, boundaryRouter, baseRequest("/v2/users")); got != "v2" {
		t.Fatalf("/v2/users should match segment-boundary prefix, got %q", got)
	}
}

func TestPriorityMethodMatcher(t *testing.T) {
	router := priorityRouter(t,
		priorityRouteSpec{
			name:      "any-method",
			createdAt: testDate(2024, 1, 1),
			match:     pathMatch(gatewayapi.PathPrefix, "/method"),
			backend:   "any",
		},
		priorityRouteSpec{
			name:      "get-method",
			createdAt: testDate(2024, 1, 2),
			match:     gatewayapi.HTTPRouteMatch{Path: &gatewayapi.PathMatch{Type: gatewayapi.PathPrefix, Value: "/method"}, Method: http.MethodGet},
			backend:   "get",
		},
	)

	if got := selectedBackendName(t, router, headerRequest("/method", http.MethodGet, "example.com", http.Header{})); got != "get" {
		t.Fatalf("GET selected %q, want get", got)
	}
	if got := selectedBackendName(t, router, headerRequest("/method", http.MethodPost, "example.com", http.Header{})); got != "any" {
		t.Fatalf("POST selected %q, want any", got)
	}
}

func TestPriorityHeaderCountCaseInsensitiveAndAND(t *testing.T) {
	router := priorityRouter(t,
		priorityRouteSpec{
			name:      "one-header",
			createdAt: testDate(2024, 1, 1),
			match: gatewayapi.HTTPRouteMatch{
				Path:    &gatewayapi.PathMatch{Type: gatewayapi.PathPrefix, Value: "/headers"},
				Headers: []gatewayapi.HeaderMatch{{Name: "X-Env", Value: "prod"}},
			},
			backend: "one-header",
		},
		priorityRouteSpec{
			name:      "two-headers",
			createdAt: testDate(2024, 1, 2),
			match: gatewayapi.HTTPRouteMatch{
				Path: &gatewayapi.PathMatch{Type: gatewayapi.PathPrefix, Value: "/headers"},
				Headers: []gatewayapi.HeaderMatch{
					{Name: "X-Env", Value: "prod"},
					{Name: "X-Version", Value: "2"},
				},
			},
			backend: "two-headers",
		},
	)

	fullHeaders := http.Header{
		"x-env":     []string{"prod"},
		"x-version": []string{"2"},
	}
	if got := selectedBackendName(t, router, headerRequest("/headers", http.MethodGet, "example.com", fullHeaders)); got != "two-headers" {
		t.Fatalf("full headers selected %q, want two-headers", got)
	}

	oneHeader := http.Header{"x-env": []string{"prod"}}
	if got := selectedBackendName(t, router, headerRequest("/headers", http.MethodGet, "example.com", oneHeader)); got != "one-header" {
		t.Fatalf("one header selected %q, want one-header", got)
	}

	wrongValue := http.Header{"x-env": []string{"prod"}, "x-version": []string{"3"}}
	if got := selectedBackendName(t, router, headerRequest("/headers", http.MethodGet, "example.com", wrongValue)); got != "one-header" {
		t.Fatalf("failed AND header should fall back to one-header, got %q", got)
	}
}

func TestPriorityQueryParameterCount(t *testing.T) {
	router := priorityRouter(t,
		priorityRouteSpec{
			name:      "one-query",
			createdAt: testDate(2024, 1, 1),
			match: gatewayapi.HTTPRouteMatch{
				Path:        &gatewayapi.PathMatch{Type: gatewayapi.PathPrefix, Value: "/query"},
				QueryParams: []gatewayapi.QueryParamMatch{{Name: "q", Value: "1"}},
			},
			backend: "one-query",
		},
		priorityRouteSpec{
			name:      "two-query",
			createdAt: testDate(2024, 1, 2),
			match: gatewayapi.HTTPRouteMatch{
				Path: &gatewayapi.PathMatch{Type: gatewayapi.PathPrefix, Value: "/query"},
				QueryParams: []gatewayapi.QueryParamMatch{
					{Name: "q", Value: "1"},
					{Name: "page", Value: "2"},
				},
			},
			backend: "two-query",
		},
	)

	fullRequest := baseRequest("/query")
	fullRequest.RawQuery = "q=1&page=2"
	if got := selectedBackendName(t, router, fullRequest); got != "two-query" {
		t.Fatalf("full query selected %q, want two-query", got)
	}

	oneRequest := baseRequest("/query")
	oneRequest.RawQuery = "q=1"
	if got := selectedBackendName(t, router, oneRequest); got != "one-query" {
		t.Fatalf("one query selected %q, want one-query", got)
	}
}

func TestPriorityTieCreationTimeAndNamespacedName(t *testing.T) {
	t.Run("older creation wins despite lexical name", func(t *testing.T) {
		router := priorityRouter(t,
			priorityRouteSpec{name: "z-old", createdAt: testDate(2024, 1, 1), match: pathMatch(gatewayapi.PathPrefix, "/tie"), backend: "z-old"},
			priorityRouteSpec{name: "a-new", createdAt: testDate(2024, 2, 1), match: pathMatch(gatewayapi.PathPrefix, "/tie"), backend: "a-new"},
		)
		if got := selectedBackendName(t, router, baseRequest("/tie")); got != "z-old" {
			t.Fatalf("selected %q, want older z-old", got)
		}
	})

	t.Run("same creation uses namespace/name lexical order", func(t *testing.T) {
		router := priorityRouter(t,
			priorityRouteSpec{namespace: "zeta", name: "route", createdAt: testDate(2024, 1, 1), match: pathMatch(gatewayapi.PathPrefix, "/tie"), backend: "zeta"},
			priorityRouteSpec{namespace: "alpha", name: "route", createdAt: testDate(2024, 1, 1), match: pathMatch(gatewayapi.PathPrefix, "/tie"), backend: "alpha"},
			priorityRouteSpec{name: "b-route", createdAt: testDate(2024, 1, 1), match: pathMatch(gatewayapi.PathPrefix, "/tie"), backend: "b"},
			priorityRouteSpec{name: "a-route", createdAt: testDate(2024, 1, 1), match: pathMatch(gatewayapi.PathPrefix, "/tie"), backend: "a"},
		)
		if got := selectedBackendName(t, router, baseRequest("/tie")); got != "alpha" {
			t.Fatalf("selected %q, want alpha/route lexical winner", got)
		}
	})
}

func TestComplexPriorityConflictResolution(t *testing.T) {
	apiHosts := []string{"api.example.com"}
	router := priorityRouter(t,
		priorityRouteSpec{
			name:      "catchall-old",
			createdAt: testDate(2023, 1, 1),
			match:     pathMatch(gatewayapi.PathPrefix, "/"),
			backend:   "catchall-old",
		},
		priorityRouteSpec{
			name:      "exact-api",
			hosts:     apiHosts,
			createdAt: testDate(2025, 1, 1),
			match:     gatewayapi.HTTPRouteMatch{Path: &gatewayapi.PathMatch{Type: gatewayapi.PathExact, Value: "/api"}, Method: http.MethodPost},
			backend:   "exact-api",
		},
		priorityRouteSpec{
			name:      "prefix-api",
			hosts:     apiHosts,
			createdAt: testDate(2024, 1, 1),
			match:     gatewayapi.HTTPRouteMatch{Path: &gatewayapi.PathMatch{Type: gatewayapi.PathPrefix, Value: "/api"}, Method: http.MethodPost},
			backend:   "prefix-api",
		},
		priorityRouteSpec{
			name:      "header-heavy",
			hosts:     apiHosts,
			createdAt: testDate(2024, 1, 3),
			match: gatewayapi.HTTPRouteMatch{
				Path:        &gatewayapi.PathMatch{Type: gatewayapi.PathPrefix, Value: "/api"},
				Method:      http.MethodPost,
				Headers:     []gatewayapi.HeaderMatch{{Name: "X-Route", Value: "v1"}, {Name: "X-Tenant", Value: "acme"}},
				QueryParams: []gatewayapi.QueryParamMatch{{Name: "q", Value: "1"}},
			},
			backend: "header-heavy",
		},
		priorityRouteSpec{
			name:      "regex-api",
			hosts:     apiHosts,
			createdAt: testDate(2024, 1, 2),
			match:     gatewayapi.HTTPRouteMatch{Path: &gatewayapi.PathMatch{Type: gatewayapi.PathRegularExp, Value: "^/api/.*"}, Method: http.MethodPost},
			backend:   "regex-api",
		},
	)

	fullHeaders := http.Header{"X-Route": []string{"v1"}, "X-Tenant": []string{"acme"}}
	fullRequest := func(path string) gatewayapi.Request {
		request := headerRequest(path, http.MethodPost, "api.example.com", fullHeaders.Clone())
		request.RawQuery = "q=1"
		return request
	}

	tests := []struct {
		name    string
		request gatewayapi.Request
		want    string
	}{
		{name: "exact path overrides richer prefix", request: fullRequest("/api"), want: "exact-api"},
		{name: "more header and query conditions win among prefixes", request: fullRequest("/api/users"), want: "header-heavy"},
		{name: "missing conjunction falls back to plain prefix", request: headerRequest("/api/users", http.MethodPost, "api.example.com", http.Header{}), want: "prefix-api"},
		{name: "prefix outranks regex", request: headerRequest("/api/regex", http.MethodPost, "api.example.com", http.Header{}), want: "prefix-api"},
		{name: "method mismatch falls through to catchall", request: headerRequest("/api", http.MethodGet, "api.example.com", fullHeaders.Clone()), want: "catchall-old"},
		{name: "hostname isolation falls through to catchall", request: headerRequest("/api/users", http.MethodPost, "other.example.com", fullHeaders.Clone()), want: "catchall-old"},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			if got := selectedBackendName(t, router, tt.request); got != tt.want {
				t.Fatalf("selected %q, want %q", got, tt.want)
			}
		})
	}
}
