package sts

import (
	"net/url"
	"strings"
	"time"
)

// ExchangeRequest is the parsed RFC 8693 token exchange request.
type ExchangeRequest struct {
	GrantType          string
	SubjectToken       string
	SubjectTokenType   string
	ActorToken         string
	ActorTokenType     string
	RequestedTokenType string
	RequestedScopes    []string
	RequestedAudiences []string
	RequestedResources []string
	RequestedSubject   string
	RequestedIssuer    string
	RequestedExpiry    time.Time
	HasRequestedExpiry bool
}

// ParseRequest parses application/x-www-form-urlencoded request parameters
// into an ExchangeRequest. Repeated scope/audience/resource parameters are
// supported in addition to the space-delimited scope parameter.
func ParseRequest(values url.Values) ExchangeRequest {
	request := ExchangeRequest{
		GrantType:          values.Get("grant_type"),
		SubjectToken:       values.Get("subject_token"),
		SubjectTokenType:   values.Get("subject_token_type"),
		ActorToken:         values.Get("actor_token"),
		ActorTokenType:     values.Get("actor_token_type"),
		RequestedTokenType: values.Get("requested_token_type"),
		RequestedSubject:   values.Get("requested_subject"),
		RequestedIssuer:    values.Get("requested_issuer"),
	}
	request.RequestedScopes = splitScopes(values.Get("scope"))
	for _, extra := range values["scope"] {
		request.RequestedScopes = append(request.RequestedScopes, splitScopes(extra)...)
	}
	request.RequestedAudiences = appendNonEmpty(nil, values["audience"]...)
	request.RequestedResources = appendNonEmpty(nil, values["resource"]...)
	if rawExpiry := values.Get("requested_expiry"); rawExpiry != "" {
		if parsed, err := time.Parse(time.RFC3339, rawExpiry); err == nil {
			request.RequestedExpiry = parsed.UTC()
			request.HasRequestedExpiry = true
		}
	}
	return request
}

// Validate enforces the RFC 8693 parameter-level rules independent of token
// contents: grant type, required tokens/types and supported token types.
func (r ExchangeRequest) Validate() error {
	if r.GrantType != GrantTypeTokenExchange {
		return stsError(ErrUnsupportedGrantType, "only urn:ietf:params:oauth:grant-type:token-exchange is supported")
	}
	if r.SubjectToken == "" {
		return stsError(ErrInvalidRequest, "subject_token is required")
	}
	if r.SubjectTokenType == "" {
		return stsError(ErrInvalidRequest, "subject_token_type is required")
	}
	if !isAcceptableTokenType(r.SubjectTokenType) {
		return stsError(ErrUnsupportedTokenType, "unsupported subject_token_type")
	}
	if (r.ActorToken == "") != (r.ActorTokenType == "") {
		return stsError(ErrInvalidRequest, "actor_token and actor_token_type must be supplied together")
	}
	if r.ActorToken != "" && !isAcceptableTokenType(r.ActorTokenType) {
		return stsError(ErrUnsupportedTokenType, "unsupported actor_token_type")
	}
	if r.RequestedTokenType != "" && !isAcceptableTokenType(r.RequestedTokenType) {
		return stsError(ErrUnsupportedTokenType, "unsupported requested_token_type")
	}
	return nil
}

func isAcceptableTokenType(tokenType string) bool {
	switch tokenType {
	case TokenTypeAccessToken, TokenTypeIDToken:
		return true
	default:
		return false
	}
}

func splitScopes(raw string) []string {
	if strings.TrimSpace(raw) == "" {
		return nil
	}
	return strings.Fields(raw)
}

func appendNonEmpty(target []string, values ...string) []string {
	for _, value := range values {
		if value != "" {
			target = append(target, value)
		}
	}
	return target
}

// uniqueValues merges string lists while preserving first-seen order.
func uniqueValues(lists ...[]string) []string {
	seen := map[string]bool{}
	result := []string{}
	for _, list := range lists {
		for _, value := range list {
			if value == "" || seen[value] {
				continue
			}
			seen[value] = true
			result = append(result, value)
		}
	}
	return result
}
