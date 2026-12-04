package gatewayapi_test

import (
	"testing"

	"prescreen.local/ps-c93505fb53/gatewayapi"
)

func checkoutGrant(namespace string) gatewayapi.ReferenceGrant {
	return gatewayapi.ReferenceGrant{
		ObjectMeta: gatewayapi.ObjectMeta{Namespace: namespace, Name: "allow-checkout", CreatedAt: testDate(2024, 1, 1)},
		Spec: gatewayapi.ReferenceGrantSpec{
			From: []gatewayapi.GrantFrom{{
				Group:     gatewayapi.GroupName,
				Kind:      gatewayapi.KindHTTPRoute,
				Namespace: "app",
			}},
			To: []gatewayapi.GrantTo{{
				Group: gatewayapi.CoreGroup,
				Kind:  gatewayapi.KindService,
				Name:  "pay",
			}},
		},
	}
}

func checkoutStore(grants ...gatewayapi.ReferenceGrant) gatewayapi.Store {
	return gatewayapi.Store{
		GatewayClasses: testGatewayClass(),
		Gateways: []gatewayapi.Gateway{
			testGateway("app", testListener("http", "", 80, gatewayapi.ProtocolHTTP, nil)),
		},
		HTTPRoutes: []gatewayapi.HTTPRoute{{
			ObjectMeta: gatewayapi.ObjectMeta{Namespace: "app", Name: "checkout", CreatedAt: testDate(2024, 1, 1)},
			Spec: gatewayapi.HTTPRouteSpec{
				ParentRefs: []gatewayapi.ParentRef{{Name: "gateway"}},
				Rules: []gatewayapi.RouteRule{{
					Matches: []gatewayapi.HTTPRouteMatch{{
						Path: &gatewayapi.PathMatch{Type: gatewayapi.PathPrefix, Value: "/checkout"},
					}},
					BackendRefs: []gatewayapi.BackendRef{{Name: "pay", Namespace: "payments"}},
				}},
			},
		}},
		ReferenceGrants: grants,
	}
}

func TestCrossNamespaceReferenceGrantLifecycle(t *testing.T) {
	store := checkoutStore(checkoutGrant("payments"))
	state := gatewayapi.Compile(store)
	route := compiledRoute(t, state, "app", "checkout")

	resolved := route.ResolvedRefs
	if resolved.Status != gatewayapi.StatusTrue || resolved.Reason != gatewayapi.ReasonResolvedRefs {
		t.Fatalf("authorized route ResolvedRefs=%+v", resolved)
	}
	parentResolved := conditionByType(t, route.Status.Parents[0].Conditions, gatewayapi.ConditionResolvedRefs)
	if parentResolved.Status != gatewayapi.StatusTrue {
		t.Fatalf("parent ResolvedRefs=%+v", parentResolved)
	}

	router := gatewayapi.NewRouter(state)
	decision := router.Route(baseRequest("/checkout"))
	if !decision.Matched || decision.StatusCode != 0 {
		t.Fatalf("authorized decision=%+v", decision)
	}
	if decision.SelectedBackend == nil || !decision.SelectedBackend.Allowed {
		t.Fatalf("selected backend not authorized: %+v", decision.SelectedBackend)
	}
	if decision.SelectedBackend.Target != (gatewayapi.NamespacedName{Namespace: "payments", Name: "pay"}) {
		t.Fatalf("target=%s", decision.SelectedBackend.Target)
	}
	if decision.SelectedBackend.GrantKey != (gatewayapi.NamespacedName{Namespace: "payments", Name: "allow-checkout"}) {
		t.Fatalf("grant key=%s", decision.SelectedBackend.GrantKey)
	}

	// Withdrawing the grant must immediately flip status and data-plane result.
	store.ReferenceGrants = nil
	withdrawnState := gatewayapi.Compile(store)
	withdrawnRoute := compiledRoute(t, withdrawnState, "app", "checkout")
	withdrawnResolved := withdrawnRoute.ResolvedRefs
	if withdrawnResolved.Status != gatewayapi.StatusFalse || withdrawnResolved.Reason != gatewayapi.ReasonRefNotPermitted {
		t.Fatalf("withdrawn ResolvedRefs=%+v", withdrawnResolved)
	}
	accepted := conditionByType(t, withdrawnRoute.Status.Parents[0].Conditions, gatewayapi.ConditionAccepted)
	if accepted.Status != gatewayapi.StatusTrue {
		t.Fatalf("attachment Accepted should remain True after grant withdrawal: %+v", accepted)
	}

	withdrawnDecision := gatewayapi.NewRouter(withdrawnState).Route(baseRequest("/checkout"))
	if withdrawnDecision.StatusCode != 500 || withdrawnDecision.Reason != gatewayapi.ReasonRefNotPermitted {
		t.Fatalf("withdrawn decision status=%d reason=%s", withdrawnDecision.StatusCode, withdrawnDecision.Reason)
	}
	if withdrawnDecision.SelectedBackend == nil || withdrawnDecision.SelectedBackend.Allowed {
		t.Fatalf("decision must select denied placeholder backend: %+v", withdrawnDecision.SelectedBackend)
	}
	if withdrawnDecision.SelectedBackend.PlaceholderStatus != 500 {
		t.Fatalf("placeholder status=%d, want 500", withdrawnDecision.SelectedBackend.PlaceholderStatus)
	}
	if withdrawnDecision.ResolvedRefsOK {
		t.Fatal("decision should expose ResolvedRefs=False")
	}
}

func TestReferenceGrantDimensionMatching(t *testing.T) {
	wrongSource := checkoutGrant("payments")
	wrongSource.Spec.From[0].Namespace = "evil"

	wrongTargetName := checkoutGrant("payments")
	wrongTargetName.Spec.To[0].Name = "other-pay"

	wrongTargetKind := checkoutGrant("payments")
	wrongTargetKind.Spec.To[0].Kind = gatewayapi.KindSecret

	wrongGroup := checkoutGrant("payments")
	wrongGroup.Spec.To[0].Group = "apps.example.com"

	wrongNamespace := checkoutGrant("other-namespace")

	tests := []struct {
		name        string
		grant       gatewayapi.ReferenceGrant
		wantAllowed bool
	}{
		{name: "exact grant", grant: checkoutGrant("payments"), wantAllowed: true},
		{name: "missing grant", grant: gatewayapi.ReferenceGrant{}, wantAllowed: false},
		{name: "wrong source namespace", grant: wrongSource, wantAllowed: false},
		{name: "wrong target name", grant: wrongTargetName, wantAllowed: false},
		{name: "wrong target kind", grant: wrongTargetKind, wantAllowed: false},
		{name: "wrong target group", grant: wrongGroup, wantAllowed: false},
		{name: "grant outside target namespace", grant: wrongNamespace, wantAllowed: false},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			var grants []gatewayapi.ReferenceGrant
			if tt.grant.Name != "" {
				grants = []gatewayapi.ReferenceGrant{tt.grant}
			}
			state := gatewayapi.Compile(checkoutStore(grants...))
			route := compiledRoute(t, state, "app", "checkout")
			if route.ResolvedRefsOK != tt.wantAllowed {
				t.Fatalf("ResolvedRefsOK=%v, want %v; condition=%+v", route.ResolvedRefsOK, tt.wantAllowed, route.ResolvedRefs)
			}
			decision := gatewayapi.NewRouter(state).Route(baseRequest("/checkout"))
			if tt.wantAllowed && decision.StatusCode != 0 {
				t.Fatalf("expected routed decision, got %+v", decision)
			}
			if !tt.wantAllowed && decision.StatusCode != 500 {
				t.Fatalf("expected 500 denied placeholder, got status=%d decision=%+v", decision.StatusCode, decision)
			}
		})
	}
}

func TestReferenceGrantAllowsAnyTargetNameWhenNameEmpty(t *testing.T) {
	grant := checkoutGrant("payments")
	grant.Spec.To[0].Name = ""
	store := checkoutStore(grant)
	state := gatewayapi.Compile(store)
	route := compiledRoute(t, state, "app", "checkout")
	if !route.ResolvedRefsOK {
		t.Fatalf("name-less To entry should grant matching group/kind: %+v", route.ResolvedRefs)
	}
}
