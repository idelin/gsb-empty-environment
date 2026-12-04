package gatewayapi

import (
	"math/rand"
	"net"
	"net/http"
	"sort"
	"strconv"
	"strings"
	"sync"
)

// Router adjudicates normalized requests against a compiled state.
type Router struct {
	State *CompiledState
	// Rand is used for weighted selection when Route is called. If nil, the
	// standard library global random source is used.
	Rand   *rand.Rand
	randMu sync.Mutex
}

// NewRouter creates a router for a compiled state.
func NewRouter(state *CompiledState) *Router {
	return &Router{State: state}
}

// Route compiles no state and adjudicates one request.
func Route(state *CompiledState, request Request) Decision {
	return NewRouter(state).Route(request)
}

// Route adjudicates one request using the router's random source, if set.
func (r *Router) Route(request Request) Decision {
	return r.route(request, nil)
}

// RouteWithRNG adjudicates one request with an explicit random source.
func (r *Router) RouteWithRNG(request Request, rng *rand.Rand) Decision {
	return r.route(request, rng)
}

type scoredCandidate struct {
	candidate *Candidate
	rank      Rank
}

func (r *Router) route(request Request, explicitRNG *rand.Rand) Decision {
	if r == nil || r.State == nil {
		return Decision{
			Matched:    false,
			StatusCode: http.StatusInternalServerError,
			Reason:     "NoCompiledState",
			Request:    NormalizeRequest(request),
		}
	}

	rng := explicitRNG
	if rng == nil && r.Rand != nil {
		r.randMu.Lock()
		defer r.randMu.Unlock()
		rng = r.Rand
	}

	normalizedRequest := NormalizeRequest(request)
	var matching []scoredCandidate

	for _, candidate := range r.State.Candidates {
		gateway := r.State.Gateways[candidate.Listener.Gateway]
		if gateway == nil {
			continue
		}
		compiledListener := gateway.Listeners[candidate.Listener.Listener]
		if compiledListener == nil {
			continue
		}
		if !listenerMatchesRequest(compiledListener.Listener, normalizedRequest) {
			continue
		}

		hostRank, hostMatches := bestHostnameRank(candidate.Route.Spec.Hostnames, normalizedRequest.Host)
		if !hostMatches {
			continue
		}
		rank, matchMatches := EvaluateMatch(candidate.Match, normalizedRequest)
		if !matchMatches {
			continue
		}
		rank.HostClass = hostRank.class
		rank.HostLabels = hostRank.labels
		rank.HostLength = hostRank.length

		matching = append(matching, scoredCandidate{candidate: candidate, rank: rank})
	}

	if len(matching) == 0 {
		return Decision{
			Matched:    false,
			StatusCode: http.StatusNotFound,
			Reason:     ReasonNoRouteMatch,
			Request:    normalizedRequest,
		}
	}

	sort.Slice(matching, func(i, j int) bool {
		if rankComparison := CompareRank(matching[i].rank, matching[j].rank); rankComparison != 0 {
			return rankComparison < 0
		}
		return CompareCandidateTie(matching[i].candidate, matching[j].candidate) < 0
	})

	winner := matching[0].candidate
	modifiedRequest, filterErr := applyFilters(normalizedRequest, winner.Rule.Filters, winner.Match)

	decision := Decision{
		Matched:        true,
		StatusCode:     0,
		Reason:         ReasonRouted,
		Listener:       winner.Listener,
		Route:          winner.Route.Key(),
		ParentRefIndex: winner.ParentRefIndex,
		RuleIndex:      winner.RuleIndex,
		MatchIndex:     winner.MatchIndex,
		Match:          winner.Match,
		Rule:           winner.Rule,
		Request:        modifiedRequest,
		Backends:       winner.Backends,
		ResolvedRefsOK: true,
	}
	if compiledRoute := r.State.Routes[winner.Route.Key()]; compiledRoute != nil {
		decision.ResolvedRefsOK = compiledRoute.ResolvedRefsOK
	}

	if filterErr != nil {
		decision.StatusCode = http.StatusInternalServerError
		decision.Reason = "InvalidFilter"
		decision.Error = filterErr.Error()
		return decision
	}

	selectedBackend, err := ChooseWeighted(winner.Backends, rng)
	if err != nil {
		decision.StatusCode = http.StatusInternalServerError
		decision.Reason = ReasonAllWeightsZero
		decision.Error = err.Error()
		return decision
	}

	decision.SelectedBackend = &selectedBackend
	if !selectedBackend.Allowed {
		decision.StatusCode = http.StatusInternalServerError
		decision.Reason = selectedBackend.AuthorizationReason
		decision.Error = selectedBackend.Message
		return decision
	}

	return decision
}

// NormalizeRequest copies the request, clones headers, parses an authority
// port and normalizes host/protocol casing.
func NormalizeRequest(request Request) Request {
	normalized := request
	if normalized.Headers == nil {
		normalized.Headers = http.Header{}
	} else {
		normalized.Headers = request.Headers.Clone()
	}

	host := strings.TrimSpace(request.Host)
	if hostWithoutPort, portText, err := net.SplitHostPort(host); err == nil {
		host = hostWithoutPort
		if normalized.Port == 0 {
			if port, parseErr := strconv.Atoi(portText); parseErr == nil {
				normalized.Port = port
			}
		}
	}
	normalized.Host = NormalizeHost(host)
	normalized.Protocol = normalizeProtocol(normalized.Protocol)
	return normalized
}

func listenerMatchesRequest(listener Listener, request Request) bool {
	if request.Protocol != "" && !strings.EqualFold(request.Protocol, listener.Protocol) {
		return false
	}
	if request.Port > 0 && listener.Port > 0 && request.Port != listener.Port {
		return false
	}
	if listener.Hostname != "" && !HostnameMatches(listener.Hostname, request.Host) {
		return false
	}
	return true
}

// RequestFromHTTP converts a net/http request into the package request model.
func RequestFromHTTP(httpRequest *http.Request) Request {
	protocol := ProtocolHTTP
	if httpRequest.TLS != nil {
		protocol = ProtocolHTTPS
	}

	var headers http.Header
	if httpRequest.Header != nil {
		headers = httpRequest.Header.Clone()
	} else {
		headers = http.Header{}
	}

	request := Request{
		Protocol: protocol,
		Method:   httpRequest.Method,
		Host:     httpRequest.Host,
		Headers:  headers,
	}
	if httpRequest.URL != nil {
		request.Path = httpRequest.URL.Path
		request.RawQuery = httpRequest.URL.RawQuery
		if httpRequest.URL.Query() != nil {
			request.Query = httpRequest.URL.Query()
		}
	}
	return request
}

// WriteDecision writes a simple adjudication status. The package does not
// proxy traffic; this helper is useful for embedding tests and adapters.
func WriteDecision(writer http.ResponseWriter, decision Decision) {
	status := decision.StatusCode
	if status == 0 {
		status = http.StatusOK
	}
	writer.Header().Set("X-Gateway-API-Route", decision.Route.String())
	if decision.SelectedBackend != nil {
		writer.Header().Set("X-Gateway-API-Backend", decision.SelectedBackend.Target.String())
	}
	if !decision.ResolvedRefsOK {
		writer.Header().Set("X-Gateway-API-Resolved-Refs", "False")
	}
	writer.WriteHeader(status)
}
