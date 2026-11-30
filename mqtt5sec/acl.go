package mqtt5sec

import (
	"errors"
	"strings"
)

var (
	// ErrAccessDenied is the base authorization failure.
	ErrAccessDenied = errors.New("mqtt5sec: access denied")
	// ErrFilterNotCovered means a requested filter is not fully contained in
	// the caller's permission set.
	ErrFilterNotCovered = errors.New("mqtt5sec: subscription filter not fully covered by permissions")
)

// trieNode stores permitted subscription filters. Edges distinguish literal
// levels, the single-level '+' wildcard and the multi-level '#' terminal.
type trieNode struct {
	literals map[string]*trieNode
	plus     *trieNode
	hash     *trieNode // node reached after consuming '#'
	terminal bool      // an explicit permission filter ends here
}

func newTrieNode() *trieNode {
	return &trieNode{literals: map[string]*trieNode{}}
}

func (n *trieNode) add(levels []string) {
	cur := n
	for _, level := range levels {
		switch level {
		case "#":
			if cur.hash == nil {
				cur.hash = newTrieNode()
			}
			cur = cur.hash
		case "+":
			if cur.plus == nil {
				cur.plus = newTrieNode()
			}
			cur = cur.plus
		default:
			next, ok := cur.literals[level]
			if !ok {
				next = newTrieNode()
				cur.literals[level] = next
			}
			cur = next
		}
	}
	cur.terminal = true
}

// covers reports whether the permission subtree rooted at n contains every
// concrete topic matched by the requested filter suffix levels.
//
// Wildcard containment never crosses '$': a '+' or '#' edge cannot cover a
// level beginning with '$', which keeps '$SYS/' (and any '$'-namespace)
// isolated from wildcard permissions.
func (n *trieNode) covers(levels []string) bool {
	if len(levels) == 0 {
		return n.terminal
	}
	level, rest := levels[0], levels[1:]

	if level == "#" {
		// Requesting '#'. We must cover the empty remainder (this node) and
		// every possible continuation.
		if !n.terminal && n.hash == nil {
			return false
		}
		if n.hash != nil && !n.hash.coversTail(nil) {
			return false
		}
		// Every one-level branch that '#' could expand into must cover the
		// unbounded tail as well.
		if n.plus != nil && !n.plus.covers(levels) {
			return false
		}
		for literal, child := range n.literals {
			if strings.HasPrefix(literal, "$") {
				continue // '#' never expands into a '$'-prefixed level
			}
			if !child.covers(levels) {
				return false
			}
		}
		return true
	}

	if level == "+" {
		// Requesting '+' spans exactly one non-'$' level. The '+' branch and
		// every literal branch must independently cover the tail.
		if n.plus != nil && !n.plus.covers(rest) {
			return false
		}
		for _, child := range n.literals {
			if !child.covers(rest) {
				return false
			}
		}
		// When no '+' branch exists, a terminal '#' permission at this node
		// covers the single non-'$' level (but never a '$' level, which the
		// requested '+' also excludes).
		return n.plus != nil || (n.hash != nil && n.hash.coversTail(rest))
	}

	// Literal level.
	if strings.HasPrefix(level, "$") {
		// Wildcards can never cover a '$'-prefixed level: only the literal
		// branch (or an exact terminal '#' handled on the literal path) can.
		child, ok := n.literals[level]
		return ok && child.covers(rest)
	}
	if child, ok := n.literals[level]; ok && child.covers(rest) {
		return true
	}
	if n.plus != nil && n.plus.covers(rest) {
		return true
	}
	if n.hash != nil && n.hash.coversTail(rest) {
		return true
	}
	return false
}

// coversTail reports whether this node, reached by a permission '#' edge,
// covers the remaining requested levels. A '#' permission absorbs zero or
// more levels but still cannot match a '$'-prefixed level.
func (n *trieNode) coversTail(rest []string) bool {
	if len(rest) == 0 {
		return n.terminal
	}
	if strings.HasPrefix(rest[0], "$") {
		return false
	}
	// The '#' absorbs the remaining non-'$' levels unconditionally.
	return n.terminal
}

// ACL holds a caller's permitted subscription filters and provides exact
// containment-based authorization.
type ACL struct {
	root *trieNode
}

// NewACL builds an ACL from the caller's allowed subscription filters.
// Shared-subscription filters are unwrapped to their inner filter first.
func NewACL(permissions []string) (*ACL, error) {
	root := newTrieNode()
	for _, perm := range permissions {
		filter := perm
		if shared, err := ParseSharedSubscription(perm); err == nil {
			filter = shared.TopicFilter
		} else if !errors.Is(err, ErrNotSharedSubscription) {
			return nil, err
		}
		if err := ValidateTopicFilter(filter); err != nil {
			return nil, err
		}
		root.add(strings.Split(filter, "/"))
	}
	return &ACL{root: root}, nil
}

// CoversFilter reports whether requested is fully contained in the permission
// set: every concrete topic the requester could receive through requested
// must already be permitted. Shared filters are unwrapped before comparison.
func (a *ACL) CoversFilter(requested string) (bool, error) {
	filter := requested
	if shared, err := ParseSharedSubscription(requested); err == nil {
		filter = shared.TopicFilter
	} else if !errors.Is(err, ErrNotSharedSubscription) {
		return false, err
	}
	if err := ValidateTopicFilter(filter); err != nil {
		return false, err
	}
	return a.root.covers(strings.Split(filter, "/")), nil
}

// AuthorizeSubscribe validates and checks a single requested subscription
// filter. It returns ErrFilterNotCovered when any part escapes permissions.
func (a *ACL) AuthorizeSubscribe(requested string) error {
	ok, err := a.CoversFilter(requested)
	if err != nil {
		return err
	}
	if !ok {
		return ErrFilterNotCovered
	}
	return nil
}

// AuthorizePublish reports whether publishing to topic is permitted, using
// the same '$'-aware matching rules against the permission filters.
func (a *ACL) AuthorizePublish(topic string) error {
	if err := ValidateTopicName(topic); err != nil {
		return err
	}
	for _, filter := range a.allFilters() {
		if MatchTopic(filter, topic) {
			return nil
		}
	}
	return ErrAccessDenied
}

func (a *ACL) allFilters() []string {
	var out []string
	var walk func(n *trieNode, prefix []string)
	walk = func(n *trieNode, prefix []string) {
		if n.terminal {
			out = append(out, strings.Join(prefix, "/"))
		}
		for literal, child := range n.literals {
			walk(child, append(append([]string{}, prefix...), literal))
		}
		if n.plus != nil {
			walk(n.plus, append(append([]string{}, prefix...), "+"))
		}
		if n.hash != nil {
			walk(n.hash, append(append([]string{}, prefix...), "#"))
		}
	}
	walk(a.root, nil)
	return out
}
