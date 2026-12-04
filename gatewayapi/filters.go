package gatewayapi

import (
	"fmt"
	"net/textproto"
	"strings"
)

func applyFilters(request Request, filters []RouteFilter, match HTTPRouteMatch) (Request, error) {
	modified := request
	for _, filter := range filters {
		switch filter.Type {
		case FilterRequestHeaderModifier:
			if filter.RequestHeaderModifier == nil {
				return modified, fmt.Errorf("RequestHeaderModifier filter requires requestHeaderModifier")
			}
			applyHeaderModifier(&modified, filter.RequestHeaderModifier)
		case FilterURLRewrite:
			if filter.URLRewrite == nil {
				return modified, fmt.Errorf("URLRewrite filter requires urlRewrite")
			}
			if err := applyURLRewrite(&modified, filter.URLRewrite, match); err != nil {
				return modified, err
			}
		default:
			return modified, fmt.Errorf("unsupported HTTPRoute filter type %q", filter.Type)
		}
	}
	return modified, nil
}

func canonicalHeaderName(name string) string {
	return textproto.CanonicalMIMEHeaderKey(strings.TrimSpace(name))
}

func removeHeaderCaseInsensitive(headers map[string][]string, name string) {
	for existingName := range headers {
		if strings.EqualFold(existingName, name) {
			delete(headers, existingName)
		}
	}
}

func setHeaderCaseInsensitive(headers map[string][]string, name, value string) {
	removeHeaderCaseInsensitive(headers, name)
	headers[canonicalHeaderName(name)] = []string{value}
}

func addHeaderCaseInsensitive(headers map[string][]string, name, value string) {
	for existingName, existingValues := range headers {
		if strings.EqualFold(existingName, name) {
			headers[existingName] = append(existingValues, value)
			return
		}
	}
	headers[canonicalHeaderName(name)] = []string{value}
}

// applyHeaderModifier applies Set, then Add, then Remove. The grouped order
// makes overlapping operations deterministic: Remove is the final authority
// for a header named in remove.
func applyHeaderModifier(request *Request, modifier *HeaderModifierFilter) {
	if request.Headers == nil {
		request.Headers = make(map[string][]string)
	}
	for _, header := range modifier.Set {
		setHeaderCaseInsensitive(request.Headers, header.Name, header.Value)
	}
	for _, header := range modifier.Add {
		addHeaderCaseInsensitive(request.Headers, header.Name, header.Value)
	}
	for _, name := range modifier.Remove {
		removeHeaderCaseInsensitive(request.Headers, name)
	}
}

func applyURLRewrite(request *Request, rewrite *URLRewriteFilter, match HTTPRouteMatch) error {
	if rewrite.Path != nil {
		pathRewrite := rewrite.Path
		switch pathRewrite.Type {
		case RewriteFullPath:
			if pathRewrite.ReplaceFullPath == "" {
				return fmt.Errorf("URLRewrite ReplaceFullPath requires a non-empty path")
			}
			request.Path = pathRewrite.ReplaceFullPath
		case RewritePrefixMatch:
			replacement := pathRewrite.ReplacePrefixMatch
			if replacement == "" {
				return fmt.Errorf("URLRewrite ReplacePrefixMatch requires a non-empty replacement path")
			}
			matchedPrefix := "/"
			if match.Path != nil {
				matchedPrefix = effectivePathValue(match.Path)
			}
			if !SegmentPrefixMatch(matchedPrefix, request.Path) {
				return fmt.Errorf("URLRewrite prefix %q does not match request path %q", matchedPrefix, request.Path)
			}
			if request.Path == matchedPrefix {
				request.Path = replacement
			} else {
				remainder := request.Path[len(matchedPrefix):]
				request.Path = replacement + remainder
			}
		default:
			return fmt.Errorf("unsupported URLRewrite path type %q", pathRewrite.Type)
		}
	}

	if strings.TrimSpace(rewrite.Hostname) != "" {
		request.Host = NormalizeHost(rewrite.Hostname)
	}
	return nil
}
