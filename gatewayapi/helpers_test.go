package gatewayapi_test

import (
	"net/http"
	"testing"
	"time"

	"prescreen.local/ps-c93505fb53/gatewayapi"
)

func testDate(year int, month time.Month, day int) time.Time {
	return time.Date(year, month, day, 0, 0, 0, 0, time.UTC)
}

func testGatewayClass() []gatewayapi.GatewayClass {
	return []gatewayapi.GatewayClass{{
		ObjectMeta: gatewayapi.ObjectMeta{Name: "gateway-class", CreatedAt: testDate(2024, 1, 1)},
		Spec:       gatewayapi.GatewayClassSpec{ControllerName: "example.com/gateway-controller"},
	}}
}

func testGateway(namespace string, listeners ...gatewayapi.Listener) gatewayapi.Gateway {
	return gatewayapi.Gateway{
		ObjectMeta: gatewayapi.ObjectMeta{Namespace: namespace, Name: "gateway", CreatedAt: testDate(2024, 1, 1)},
		Spec: gatewayapi.GatewaySpec{
			GatewayClassName: "gateway-class",
			Listeners:        listeners,
		},
	}
}

func testListener(name, hostname string, port int, protocol string, allowedRoutes *gatewayapi.AllowedRoutes) gatewayapi.Listener {
	return gatewayapi.Listener{
		Name:          name,
		Hostname:      hostname,
		Port:          port,
		Protocol:      protocol,
		AllowedRoutes: allowedRoutes,
	}
}

func sameNamespaceRoutes() *gatewayapi.AllowedRoutes {
	return &gatewayapi.AllowedRoutes{Namespaces: &gatewayapi.RouteNamespaces{From: gatewayapi.NamespaceSame}}
}

func allNamespacesRoutes() *gatewayapi.AllowedRoutes {
	return &gatewayapi.AllowedRoutes{Namespaces: &gatewayapi.RouteNamespaces{From: gatewayapi.NamespaceAll}}
}

func selectorRoutes(labels map[string]string) *gatewayapi.AllowedRoutes {
	return &gatewayapi.AllowedRoutes{
		Namespaces: &gatewayapi.RouteNamespaces{
			From:     gatewayapi.NamespaceSelector,
			Selector: gatewayapi.LabelSelector{MatchLabels: labels},
		},
	}
}

func conditionByType(t *testing.T, conditions []gatewayapi.Condition, conditionType string) gatewayapi.Condition {
	t.Helper()
	for _, condition := range conditions {
		if condition.Type == conditionType {
			return condition
		}
	}
	t.Fatalf("condition %q not found in %#v", conditionType, conditions)
	return gatewayapi.Condition{}
}

func compiledRoute(t *testing.T, state *gatewayapi.CompiledState, namespace, name string) *gatewayapi.CompiledRoute {
	t.Helper()
	route, ok := state.Routes[gatewayapi.NamespacedName{Namespace: namespace, Name: name}]
	if !ok {
		t.Fatalf("route %s/%s missing from compiled state", namespace, name)
	}
	return route
}

func baseRequest(path string) gatewayapi.Request {
	return gatewayapi.Request{
		Protocol: gatewayapi.ProtocolHTTP,
		Method:   http.MethodGet,
		Host:     "example.com",
		Path:     path,
		Headers:  http.Header{},
	}
}

func headerRequest(path string, method string, host string, headers http.Header) gatewayapi.Request {
	return gatewayapi.Request{
		Protocol: gatewayapi.ProtocolHTTP,
		Method:   method,
		Host:     host,
		Path:     path,
		Headers:  headers,
	}
}

func routerForRule(t *testing.T, rule gatewayapi.RouteRule, hostnames ...string) *gatewayapi.Router {
	t.Helper()
	store := gatewayapi.Store{
		GatewayClasses: testGatewayClass(),
		Gateways:       []gatewayapi.Gateway{testGateway("default", testListener("http", "", 80, gatewayapi.ProtocolHTTP, nil))},
		HTTPRoutes: []gatewayapi.HTTPRoute{{
			ObjectMeta: gatewayapi.ObjectMeta{Namespace: "default", Name: "test-route", CreatedAt: testDate(2024, 1, 1)},
			Spec: gatewayapi.HTTPRouteSpec{
				ParentRefs: []gatewayapi.ParentRef{{Name: "gateway"}},
				Hostnames:  hostnames,
				Rules:      []gatewayapi.RouteRule{rule},
			},
		}},
	}
	return gatewayapi.NewRouter(gatewayapi.Compile(store))
}
