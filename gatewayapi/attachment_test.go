package gatewayapi_test

import (
	"testing"

	"prescreen.local/ps-c93505fb53/gatewayapi"
)

func basicHTTPRoute(namespace string, parentRefs ...gatewayapi.ParentRef) gatewayapi.HTTPRoute {
	if len(parentRefs) == 0 {
		parentRefs = []gatewayapi.ParentRef{{Name: "gateway"}}
	}
	return gatewayapi.HTTPRoute{
		ObjectMeta: gatewayapi.ObjectMeta{Namespace: namespace, Name: "route", CreatedAt: testDate(2024, 1, 1)},
		Spec: gatewayapi.HTTPRouteSpec{
			ParentRefs: parentRefs,
			Rules: []gatewayapi.RouteRule{{
				BackendRefs: []gatewayapi.BackendRef{{Name: "backend", Port: 8080}},
			}},
		},
	}
}

func TestAcceptedAttachmentGeneratesConditionsAndBinding(t *testing.T) {
	store := gatewayapi.Store{
		GatewayClasses: testGatewayClass(),
		Gateways: []gatewayapi.Gateway{
			testGateway("edge", testListener("http", "*.example.com", 80, gatewayapi.ProtocolHTTP, nil)),
		},
		HTTPRoutes: []gatewayapi.HTTPRoute{{
			ObjectMeta: gatewayapi.ObjectMeta{Namespace: "edge", Name: "api", CreatedAt: testDate(2024, 1, 1)},
			Spec: gatewayapi.HTTPRouteSpec{
				ParentRefs: []gatewayapi.ParentRef{{Name: "gateway"}},
				Hostnames:  []string{"api.example.com"},
				Rules: []gatewayapi.RouteRule{{
					Matches:     []gatewayapi.HTTPRouteMatch{{Path: &gatewayapi.PathMatch{Type: gatewayapi.PathPrefix, Value: "/api"}}},
					BackendRefs: []gatewayapi.BackendRef{{Name: "api-backend"}},
				}},
			},
		}},
	}

	state := gatewayapi.Compile(store)
	route := compiledRoute(t, state, "edge", "api")
	if len(route.Status.Parents) != 1 {
		t.Fatalf("parents = %d, want 1", len(route.Status.Parents))
	}
	parent := route.Status.Parents[0]

	accepted := conditionByType(t, parent.Conditions, gatewayapi.ConditionAccepted)
	if accepted.Status != gatewayapi.StatusTrue || accepted.Reason != gatewayapi.ReasonAccepted {
		t.Fatalf("Accepted condition = %+v, want True/Accepted", accepted)
	}
	resolved := conditionByType(t, parent.Conditions, gatewayapi.ConditionResolvedRefs)
	if resolved.Status != gatewayapi.StatusTrue || resolved.Reason != gatewayapi.ReasonResolvedRefs {
		t.Fatalf("ResolvedRefs condition = %+v, want True/ResolvedRefs", resolved)
	}
	if len(parent.Bindings) != 1 {
		t.Fatalf("bindings = %d, want 1", len(parent.Bindings))
	}
	binding := parent.Bindings[0]
	if binding.Listener.Listener != "http" || binding.Listener.Gateway.String() != "edge/gateway" {
		t.Fatalf("unexpected listener key %s", binding.Listener)
	}
	if len(binding.HostIntersections) != 1 || binding.HostIntersections[0].Intersection != "api.example.com" {
		t.Fatalf("host intersections = %#v", binding.HostIntersections)
	}
	if len(state.Candidates) != 1 {
		t.Fatalf("candidates = %d, want 1", len(state.Candidates))
	}
}

func TestListenerAllowedRoutesNamespacePolicies(t *testing.T) {
	tests := []struct {
		name            string
		allowed         *gatewayapi.AllowedRoutes
		routeNamespace  string
		namespaceLabels map[string]string
		wantAccepted    bool
		wantReason      string
	}{
		{
			name:            "Same denies cross namespace route",
			allowed:         sameNamespaceRoutes(),
			routeNamespace:  "apps",
			namespaceLabels: map[string]string{"team": "platform"},
			wantAccepted:    false,
			wantReason:      gatewayapi.ReasonNotAllowedByListeners,
		},
		{
			name:            "All allows cross namespace route",
			allowed:         allNamespacesRoutes(),
			routeNamespace:  "apps",
			namespaceLabels: map[string]string{"team": "platform"},
			wantAccepted:    true,
		},
		{
			name:            "Selector matches namespace labels",
			allowed:         selectorRoutes(map[string]string{"team": "platform"}),
			routeNamespace:  "apps",
			namespaceLabels: map[string]string{"team": "platform"},
			wantAccepted:    true,
		},
		{
			name:            "Selector denies namespace without labels",
			allowed:         selectorRoutes(map[string]string{"team": "platform"}),
			routeNamespace:  "other",
			namespaceLabels: nil,
			wantAccepted:    false,
			wantReason:      gatewayapi.ReasonNotAllowedByListeners,
		},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			store := gatewayapi.Store{
				GatewayClasses: testGatewayClass(),
				Gateways: []gatewayapi.Gateway{
					testGateway("infra", testListener("http", "", 80, gatewayapi.ProtocolHTTP, tt.allowed)),
				},
				Namespaces: []gatewayapi.Namespace{{
					ObjectMeta: gatewayapi.ObjectMeta{Name: tt.routeNamespace, Labels: tt.namespaceLabels},
				}},
				HTTPRoutes: []gatewayapi.HTTPRoute{
					basicHTTPRoute(tt.routeNamespace, gatewayapi.ParentRef{Name: "gateway", Namespace: "infra"}),
				},
			}

			state := gatewayapi.Compile(store)
			route := compiledRoute(t, state, tt.routeNamespace, "route")
			accepted := conditionByType(t, route.Status.Parents[0].Conditions, gatewayapi.ConditionAccepted)
			if accepted.Status == gatewayapi.StatusTrue != tt.wantAccepted {
				t.Fatalf("Accepted status=%s reason=%s message=%s", accepted.Status, accepted.Reason, accepted.Message)
			}
			if !tt.wantAccepted && accepted.Reason != tt.wantReason {
				t.Fatalf("reason=%q, want %q; message=%s", accepted.Reason, tt.wantReason, accepted.Message)
			}
			if tt.wantAccepted && len(route.Status.Parents[0].Bindings) != 1 {
				t.Fatalf("expected one binding, got %#v", route.Status.Parents[0].Bindings)
			}
		})
	}
}

func TestParentRefSectionPortProtocolAndHostname(t *testing.T) {
	store := gatewayapi.Store{
		GatewayClasses: testGatewayClass(),
		Gateways: []gatewayapi.Gateway{testGateway("edge",
			testListener("http", "", 80, gatewayapi.ProtocolHTTP, nil),
			testListener("https", "api.example.com", 443, gatewayapi.ProtocolHTTPS, nil),
			testListener("tcp", "tcp.example.com", 9000, "TCP", nil),
		)},
		HTTPRoutes: []gatewayapi.HTTPRoute{{
			ObjectMeta: gatewayapi.ObjectMeta{Namespace: "edge", Name: "multi-parent", CreatedAt: testDate(2024, 1, 1)},
			Spec: gatewayapi.HTTPRouteSpec{
				Hostnames: []string{"api.example.com"},
				ParentRefs: []gatewayapi.ParentRef{
					{Name: "gateway", SectionName: "missing"},
					{Name: "gateway", SectionName: "http", Port: 80},
					{Name: "gateway", SectionName: "https", Port: 443},
					{Name: "gateway", SectionName: "https", Port: 8443},
					{Name: "gateway", SectionName: "tcp", Port: 9000},
				},
				Rules: []gatewayapi.RouteRule{{BackendRefs: []gatewayapi.BackendRef{{Name: "backend"}}}},
			},
		}},
	}

	state := gatewayapi.Compile(store)
	route := compiledRoute(t, state, "edge", "multi-parent")
	if len(route.Status.Parents) != 5 {
		t.Fatalf("parents = %d, want 5", len(route.Status.Parents))
	}

	want := []struct {
		status gatewayapi.ConditionStatus
		reason string
	}{
		{gatewayapi.StatusFalse, gatewayapi.ReasonNoMatchingParent},
		{gatewayapi.StatusTrue, gatewayapi.ReasonAccepted},
		{gatewayapi.StatusTrue, gatewayapi.ReasonAccepted},
		{gatewayapi.StatusFalse, gatewayapi.ReasonNoMatchingParent},
		{gatewayapi.StatusFalse, gatewayapi.ReasonUnsupportedProtocol},
	}
	for index, expected := range want {
		condition := conditionByType(t, route.Status.Parents[index].Conditions, gatewayapi.ConditionAccepted)
		if condition.Status != expected.status || condition.Reason != expected.reason {
			t.Fatalf("parent %d condition = %s/%s, want %s/%s; message=%s",
				index, condition.Status, condition.Reason, expected.status, expected.reason, condition.Message)
		}
	}
	if len(state.Candidates) != 2 {
		t.Fatalf("candidates = %d, want two accepted listener bindings", len(state.Candidates))
	}
	if len(route.Status.Parents[2].Bindings[0].HostIntersections) != 1 {
		t.Fatalf("HTTPS listener hostname intersection missing: %#v", route.Status.Parents[2].Bindings)
	}
}

func TestHostnameMismatchRejectsAttachment(t *testing.T) {
	store := gatewayapi.Store{
		GatewayClasses: testGatewayClass(),
		Gateways: []gatewayapi.Gateway{
			testGateway("edge", testListener("http", "*.example.com", 80, gatewayapi.ProtocolHTTP, nil)),
		},
		HTTPRoutes: []gatewayapi.HTTPRoute{{
			ObjectMeta: gatewayapi.ObjectMeta{Namespace: "edge", Name: "foreign-host", CreatedAt: testDate(2024, 1, 1)},
			Spec: gatewayapi.HTTPRouteSpec{
				ParentRefs: []gatewayapi.ParentRef{{Name: "gateway"}},
				Hostnames:  []string{"other.example.net"},
				Rules:      []gatewayapi.RouteRule{{BackendRefs: []gatewayapi.BackendRef{{Name: "backend"}}}},
			},
		}},
	}

	state := gatewayapi.Compile(store)
	route := compiledRoute(t, state, "edge", "foreign-host")
	accepted := conditionByType(t, route.Status.Parents[0].Conditions, gatewayapi.ConditionAccepted)
	if accepted.Status != gatewayapi.StatusFalse || accepted.Reason != gatewayapi.ReasonNoMatchingListenerHostname {
		t.Fatalf("Accepted = %+v, want False/%s", accepted, gatewayapi.ReasonNoMatchingListenerHostname)
	}
	if len(state.Candidates) != 0 {
		t.Fatalf("mismatched route produced %d candidates", len(state.Candidates))
	}
}

func TestGatewayClassPresenceAndControllerOwnership(t *testing.T) {
	storeWithoutClass := gatewayapi.Store{
		Gateways:   []gatewayapi.Gateway{testGateway("edge", testListener("http", "", 80, gatewayapi.ProtocolHTTP, nil))},
		HTTPRoutes: []gatewayapi.HTTPRoute{basicHTTPRoute("edge")},
	}
	state := gatewayapi.Compile(storeWithoutClass)
	gatewayCondition := conditionByType(t, state.Gateways[gatewayapi.NamespacedName{Namespace: "edge", Name: "gateway"}].Conditions, gatewayapi.ConditionAccepted)
	if gatewayCondition.Reason != "GatewayClassNotFound" {
		t.Fatalf("Gateway condition reason=%q, want GatewayClassNotFound", gatewayCondition.Reason)
	}
	route := compiledRoute(t, state, "edge", "route")
	accepted := conditionByType(t, route.Status.Parents[0].Conditions, gatewayapi.ConditionAccepted)
	if accepted.Status != gatewayapi.StatusFalse || accepted.Reason != gatewayapi.ReasonNoMatchingParent {
		t.Fatalf("route Accepted = %+v, want False/NoMatchingParent", accepted)
	}

	storeWithClass := gatewayapi.Store{
		GatewayClasses: testGatewayClass(),
		Gateways:       []gatewayapi.Gateway{testGateway("edge", testListener("http", "", 80, gatewayapi.ProtocolHTTP, nil))},
		HTTPRoutes:     []gatewayapi.HTTPRoute{basicHTTPRoute("edge")},
	}
	compiler := gatewayapi.NewCompiler(storeWithClass)
	compiler.ControllerName = "another-controller"
	controlledState := compiler.Compile()
	controlledGatewayCondition := conditionByType(t, controlledState.Gateways[gatewayapi.NamespacedName{Namespace: "edge", Name: "gateway"}].Conditions, gatewayapi.ConditionAccepted)
	if controlledGatewayCondition.Reason != "ControllerNameMismatch" {
		t.Fatalf("Gateway condition reason=%q, want ControllerNameMismatch", controlledGatewayCondition.Reason)
	}
	controlledRoute := compiledRoute(t, controlledState, "edge", "route")
	controlledAccepted := conditionByType(t, controlledRoute.Status.Parents[0].Conditions, gatewayapi.ConditionAccepted)
	if controlledAccepted.Status != gatewayapi.StatusFalse {
		t.Fatalf("route should not attach to uncontrolled GatewayClass: %+v", controlledAccepted)
	}
}
