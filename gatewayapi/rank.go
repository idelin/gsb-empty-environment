package gatewayapi

import (
	"net/http"
	"net/url"
	"regexp"
	"strings"
)

// Rank is the request-independent or request-specific specificity tuple used
// by the Gateway API ordering rules required by this package.
type Rank struct {
	HostClass    int
	HostLabels   int
	HostLength   int
	PathClass    int
	PathLength   int
	PathSegments int
	MethodSet    int
	Method       string
	HeaderCount  int
	QueryCount   int
}

func compareDescending(a, b int) int {
	switch {
	case a > b:
		return -1
	case a < b:
		return 1
	default:
		return 0
	}
}

func compareAscending(a, b string) int {
	return strings.Compare(a, b)
}

// CompareRank returns negative when a has higher precedence than b.
func CompareRank(a, b Rank) int {
	checks := []int{
		compareDescending(a.HostClass, b.HostClass),
		compareDescending(a.HostLabels, b.HostLabels),
		compareDescending(a.HostLength, b.HostLength),
		compareDescending(a.PathClass, b.PathClass),
		compareDescending(a.PathLength, b.PathLength),
		compareDescending(a.PathSegments, b.PathSegments),
		compareDescending(a.MethodSet, b.MethodSet),
		compareDescending(a.HeaderCount, b.HeaderCount),
		compareDescending(a.QueryCount, b.QueryCount),
	}
	for _, result := range checks {
		if result != 0 {
			return result
		}
	}
	return compareAscending(a.Method, b.Method)
}

func effectivePathType(path *PathMatch) string {
	if path == nil || strings.TrimSpace(path.Type) == "" {
		return PathPrefix
	}
	return path.Type
}

func effectivePathValue(path *PathMatch) string {
	if path == nil || strings.TrimSpace(path.Value) == "" {
		return "/"
	}
	return path.Value
}

func pathSegmentCount(path string) int {
	count := 0
	for _, segment := range strings.Split(strings.Trim(path, "/"), "/") {
		if segment != "" {
			count++
		}
	}
	return count
}

// SegmentPrefixMatch implements complete path-segment boundary matching.
// Prefix /v2 matches /v2, /v2/ and /v2/users, but never /v20.
func SegmentPrefixMatch(prefix, path string) bool {
	if prefix == path {
		return true
	}
	if !strings.HasPrefix(path, prefix) {
		return false
	}
	if strings.HasSuffix(prefix, "/") {
		return true
	}
	return strings.HasPrefix(path[len(prefix):], "/")
}

func pathRankForMatch(path *PathMatch, requestPath string) (Rank, bool) {
	if path == nil {
		return Rank{}, true
	}

	pathType := effectivePathType(path)
	value := effectivePathValue(path)
	rank := Rank{
		PathLength:   len(value),
		PathSegments: pathSegmentCount(value),
	}

	switch pathType {
	case PathExact:
		if requestPath != value {
			return Rank{}, false
		}
		rank.PathClass = 3
		return rank, true
	case PathPrefix:
		if !SegmentPrefixMatch(value, requestPath) {
			return Rank{}, false
		}
		rank.PathClass = 2
		return rank, true
	case PathRegularExp:
		expression, err := regexp.Compile(value)
		if err != nil || !expression.MatchString(requestPath) {
			return Rank{}, false
		}
		rank.PathClass = 1
		return rank, true
	default:
		return Rank{}, false
	}
}

func staticPathRank(path *PathMatch) Rank {
	if path == nil {
		return Rank{}
	}
	value := effectivePathValue(path)
	rank := Rank{PathLength: len(value), PathSegments: pathSegmentCount(value)}
	switch effectivePathType(path) {
	case PathExact:
		rank.PathClass = 3
	case PathPrefix:
		rank.PathClass = 2
	case PathRegularExp:
		rank.PathClass = 1
	}
	return rank
}

func normalizeMatcherType(matcherType string) string {
	if strings.TrimSpace(matcherType) == "" {
		return MatchExact
	}
	return matcherType
}

func matcherValueMatches(matcherType, expected, actual string) bool {
	switch normalizeMatcherType(matcherType) {
	case MatchRegularExp:
		expression, err := regexp.Compile(expected)
		return err == nil && expression.MatchString(actual)
	case MatchExact:
		return expected == actual
	default:
		return false
	}
}

func headerValuesCaseInsensitive(headers http.Header, name string) []string {
	var values []string
	for headerName, headerValues := range headers {
		if strings.EqualFold(headerName, name) {
			values = append(values, headerValues...)
		}
	}
	return values
}

func matchHeaders(matches []HeaderMatch, headers http.Header) bool {
	for _, headerMatch := range matches {
		if strings.TrimSpace(headerMatch.Name) == "" {
			return false
		}
		values := headerValuesCaseInsensitive(headers, headerMatch.Name)
		if len(values) == 0 {
			return false
		}
		matched := false
		for _, value := range values {
			if matcherValueMatches(headerMatch.Type, headerMatch.Value, value) {
				matched = true
				break
			}
		}
		if !matched {
			return false
		}
	}
	return true
}

func queryValuesForRequest(request Request) url.Values {
	if request.Query != nil {
		return request.Query
	}
	if request.RawQuery == "" {
		return url.Values{}
	}
	values, err := url.ParseQuery(request.RawQuery)
	if err != nil {
		return url.Values{}
	}
	return values
}

func matchQueryParams(matches []QueryParamMatch, request Request) bool {
	values := queryValuesForRequest(request)
	for _, queryMatch := range matches {
		if strings.TrimSpace(queryMatch.Name) == "" {
			return false
		}
		queryValues := values[queryMatch.Name]
		if len(queryValues) == 0 {
			return false
		}
		matched := false
		for _, value := range queryValues {
			if matcherValueMatches(queryMatch.Type, queryMatch.Value, value) {
				matched = true
				break
			}
		}
		if !matched {
			return false
		}
	}
	return true
}

// EvaluateMatch checks all conjunction conditions and returns the specificity
// rank for a matching request.
func EvaluateMatch(match HTTPRouteMatch, request Request) (Rank, bool) {
	rank, pathMatches := pathRankForMatch(match.Path, request.Path)
	if !pathMatches {
		return Rank{}, false
	}

	if match.Method != "" && !strings.EqualFold(match.Method, request.Method) {
		return Rank{}, false
	}
	if !matchHeaders(match.Headers, request.Headers) {
		return Rank{}, false
	}
	if !matchQueryParams(match.QueryParams, request) {
		return Rank{}, false
	}

	if match.Method != "" {
		rank.MethodSet = 1
		rank.Method = strings.ToUpper(match.Method)
	}
	rank.HeaderCount = len(match.Headers)
	rank.QueryCount = len(match.QueryParams)
	return rank, true
}

func staticMatchRank(match HTTPRouteMatch) Rank {
	rank := staticPathRank(match.Path)
	if match.Method != "" {
		rank.MethodSet = 1
		rank.Method = strings.ToUpper(match.Method)
	}
	rank.HeaderCount = len(match.Headers)
	rank.QueryCount = len(match.QueryParams)
	return rank
}

func effectiveMatches(rule RouteRule) []HTTPRouteMatch {
	if len(rule.Matches) == 0 {
		return []HTTPRouteMatch{{Path: &PathMatch{Type: PathPrefix, Value: "/"}}}
	}
	return rule.Matches
}
