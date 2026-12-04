// Package gatewayapi implements a dependency-free Gateway API v1 route
// compilation and adjudication engine.
//
// The package is intended to be embedded in a gateway controller. It converts
// GatewayClass, Gateway, HTTPRoute and ReferenceGrant resources into ordered
// listener-bound candidates, evaluates requests against those candidates,
// enforces cross-namespace ReferenceGrant authorization, selects weighted
// backends and applies HTTPRoute filters.
package gatewayapi

import (
	"net/http"
	"net/url"
	"time"
)

const (
	// GroupName is the canonical Gateway API group.
	GroupName = "gateway.networking.k8s.io"
	// CoreGroup is the Kubernetes core API group, represented by an empty string.
	CoreGroup = ""

	KindGatewayClass = "GatewayClass"
	KindGateway      = "Gateway"
	KindHTTPRoute    = "HTTPRoute"
	KindService      = "Service"
	KindSecret       = "Secret"

	ProtocolHTTP  = "HTTP"
	ProtocolHTTPS = "HTTPS"
)

const (
	NamespaceSame     = "Same"
	NamespaceAll      = "All"
	NamespaceSelector = "Selector"
)

const (
	PathExact          = "Exact"
	PathPrefix         = "PathPrefix"
	PathRegularExp     = "RegularExpression"
	MatchExact         = "Exact"
	MatchRegularExp    = "RegularExpression"
	RewriteFullPath    = "ReplaceFullPath"
	RewritePrefixMatch = "ReplacePrefixMatch"

	FilterURLRewrite            = "URLRewrite"
	FilterRequestHeaderModifier = "RequestHeaderModifier"
)

const (
	ConditionAccepted        = "Accepted"
	ConditionResolvedRefs    = "ResolvedRefs"
	ConditionProgrammed      = "Programmed"
	ConditionGatewayAccepted = "Accepted"
)

const (
	StatusTrue    ConditionStatus = "True"
	StatusFalse   ConditionStatus = "False"
	StatusUnknown ConditionStatus = "Unknown"
)

const (
	ReasonAccepted                   = "Accepted"
	ReasonResolvedRefs               = "ResolvedRefs"
	ReasonNoMatchingParent           = "NoMatchingParent"
	ReasonNotAllowedByListeners      = "NotAllowedByListeners"
	ReasonNoMatchingListenerHostname = "NoMatchingListenerHostname"
	ReasonUnsupportedProtocol        = "UnsupportedProtocol"
	ReasonRefNotPermitted            = "RefNotPermitted"
	ReasonBackendNotFound            = "BackendNotFound"
	ReasonInvalidKind                = "InvalidKind"
	ReasonNoRouteMatch               = "NoRouteMatch"
	ReasonAllWeightsZero             = "AllBackendWeightsZero"
	ReasonRouted                     = "Routed"
)

// ConditionStatus is the status of a Kubernetes-style condition.
type ConditionStatus string

// NamespacedName identifies a namespaced Kubernetes resource.
type NamespacedName struct {
	Namespace string
	Name      string
}

// String renders namespace/name.
func (n NamespacedName) String() string {
	if n.Namespace == "" {
		return n.Name
	}
	return n.Namespace + "/" + n.Name
}

// ObjectMeta contains the metadata fields used by the compiler.
type ObjectMeta struct {
	Namespace   string
	Name        string
	CreatedAt   time.Time
	Generation  int64
	Labels      map[string]string
	Annotations map[string]string
}

// Key returns the namespaced name of the object.
func (m ObjectMeta) Key() NamespacedName {
	return NamespacedName{Namespace: m.Namespace, Name: m.Name}
}

// Condition is a Kubernetes-style status condition.
type Condition struct {
	Type               string          `json:"type"`
	Status             ConditionStatus `json:"status"`
	Reason             string          `json:"reason"`
	Message            string          `json:"message,omitempty"`
	ObservedGeneration int64           `json:"observedGeneration,omitempty"`
	LastTransitionTime time.Time       `json:"lastTransitionTime,omitempty"`
}

// GatewayClass is a cluster-scoped Gateway class resource.
type GatewayClass struct {
	ObjectMeta
	Spec GatewayClassSpec
}

// GatewayClassSpec describes the controller responsible for a class.
type GatewayClassSpec struct {
	ControllerName string
	Description    string
}

// Gateway is a Gateway API Gateway resource.
type Gateway struct {
	ObjectMeta
	Spec GatewaySpec
}

// GatewaySpec contains the class name and listeners.
type GatewaySpec struct {
	GatewayClassName string
	Listeners        []Listener
}

// Listener describes one Gateway listener.
type Listener struct {
	Name          string
	Hostname      string
	Port          int
	Protocol      string
	AllowedRoutes *AllowedRoutes
}

// AllowedRoutes defines which HTTPRoutes may attach to a listener.
type AllowedRoutes struct {
	Namespaces *RouteNamespaces
	Kinds      []RouteGroupKind
}

// RouteNamespaces selects route namespaces.
type RouteNamespaces struct {
	From     string
	Selector LabelSelector
}

// LabelSelector is a small standard-library implementation of the Kubernetes
// label selector subset used by Gateway API.
type LabelSelector struct {
	MatchLabels      map[string]string
	MatchExpressions []LabelSelectorRequirement
}

// LabelSelectorRequirement is one set-based selector requirement.
type LabelSelectorRequirement struct {
	Key      string
	Operator string
	Values   []string
}

// RouteGroupKind identifies an allowed route kind.
type RouteGroupKind struct {
	Group string
	Kind  string
}

// Namespace supplies namespace labels used by Selector policies.
type Namespace struct {
	ObjectMeta
}

// ReferenceGrant is an explicit cross-namespace authorization resource. It
// lives in the target namespace of the referenced backend.
type ReferenceGrant struct {
	ObjectMeta
	Spec ReferenceGrantSpec
}

// ReferenceGrantSpec contains source and target selectors.
type ReferenceGrantSpec struct {
	From []GrantFrom
	To   []GrantTo
}

// GrantFrom matches the referencing resource.
type GrantFrom struct {
	Group     string
	Kind      string
	Namespace string
}

// GrantTo matches the referenced resource.
type GrantTo struct {
	Group string
	Kind  string
	Name  string
}

// HTTPRoute is a Gateway API HTTPRoute resource.
type HTTPRoute struct {
	ObjectMeta
	Spec HTTPRouteSpec
}

// HTTPRouteSpec contains parent references, hostnames and rules.
type HTTPRouteSpec struct {
	ParentRefs []ParentRef
	Hostnames  []string
	Rules      []RouteRule
}

// ParentRef references a Gateway and optionally a listener section/port.
type ParentRef struct {
	Name        string
	Namespace   string
	SectionName string
	Port        int
	Group       string
	Kind        string
}

// RouteRule is one HTTPRoute rule. Matches within a rule are ORed; conditions
// within one match are ANDed.
type RouteRule struct {
	Matches     []HTTPRouteMatch
	BackendRefs []BackendRef
	Filters     []RouteFilter
}

// HTTPRouteMatch is one conjunction of match conditions.
type HTTPRouteMatch struct {
	Path        *PathMatch
	Method      string
	Headers     []HeaderMatch
	QueryParams []QueryParamMatch
}

// PathMatch matches an HTTP path.
type PathMatch struct {
	Type  string
	Value string
}

// HeaderMatch matches one request header. Header names are case-insensitive.
type HeaderMatch struct {
	Name  string
	Value string
	Type  string
}

// QueryParamMatch matches one query parameter.
type QueryParamMatch struct {
	Name  string
	Value string
	Type  string
}

// BackendRef references a backend and optionally assigns traffic weight.
// A nil Weight means the Gateway API default weight of one.
type BackendRef struct {
	Name      string
	Namespace string
	Port      int
	Group     string
	Kind      string
	Weight    *int
}

// WeightPtr returns a pointer to weight, useful for constructing BackendRef.
func WeightPtr(weight int) *int {
	return &weight
}

// RouteFilter is one HTTPRoute filter.
type RouteFilter struct {
	Type                  string
	URLRewrite            *URLRewriteFilter
	RequestHeaderModifier *HeaderModifierFilter
}

// URLRewriteFilter rewrites the request path and/or host.
type URLRewriteFilter struct {
	Path     *URLRewritePath
	Hostname string
}

// URLRewritePath describes full-path or prefix replacement.
type URLRewritePath struct {
	Type               string
	ReplaceFullPath    string
	ReplacePrefixMatch string
}

// HeaderModifierFilter modifies request headers.
type HeaderModifierFilter struct {
	Set    []HTTPHeader
	Add    []HTTPHeader
	Remove []string
}

// HTTPHeader is a named header value.
type HTTPHeader struct {
	Name  string
	Value string
}

// Request is the normalized request adjudicated by a Router.
type Request struct {
	Protocol string
	Method   string
	Host     string
	Port     int
	Path     string
	RawQuery string
	Query    url.Values
	Headers  http.Header
}

// Decision is the compiled adjudication result.
type Decision struct {
	Matched         bool
	StatusCode      int
	Reason          string
	Error           string
	Listener        ListenerKey
	Route           NamespacedName
	ParentRefIndex  int
	RuleIndex       int
	MatchIndex      int
	Match           HTTPRouteMatch
	Rule            RouteRule
	Request         Request
	Backends        []ResolvedBackend
	SelectedBackend *ResolvedBackend
	ResolvedRefsOK  bool
}
