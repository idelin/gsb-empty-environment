package toml

// keyMap keeps the semantic child index behind a small interface so the
// parser's hot path stays independent of its storage strategy.
type keyMap struct {
	m map[string]*node
}

func (m *keyMap) get(key string) (*node, bool) {
	child, ok := m.m[key]
	return child, ok
}

func (m *keyMap) set(key string, child *node) {
	if m.m == nil {
		m.m = make(map[string]*node)
	}
	m.m[key] = child
}

func (m *keyMap) reserve(n int) {
	if m.m == nil && n > 0 {
		m.m = make(map[string]*node, n)
	}
}
