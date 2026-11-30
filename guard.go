package sqlguard

import (
	"fmt"
	"sync"
)

// Guard is a concurrency-safe registry of precompiled parameterized query
// templates.
type Guard struct {
	mu        sync.RWMutex
	config    Config
	templates map[string]*Template
}

// NewGuard creates a template guard for one concrete dialect.
func NewGuard(cfg Config) (*Guard, error) {
	config, err := resolveConfigValue(cfg, nil)
	if err != nil {
		return nil, err
	}
	return &Guard{
		config:    config,
		templates: make(map[string]*Template),
	}, nil
}

// New is an alias for NewGuard.
func New(cfg Config) (*Guard, error) {
	return NewGuard(cfg)
}

// Config returns a copy of the guard configuration.
func (g *Guard) Config() Config {
	if g == nil {
		return Config{}
	}
	g.mu.RLock()
	defer g.mu.RUnlock()
	return g.config
}

// Register precompiles and stores a named template. Register rejects empty
// templates, multi-statement templates, duplicate names, and malformed SQL.
func (g *Guard) Register(name, templateSQL string) error {
	if g == nil {
		return fmt.Errorf("sqlguard: nil guard")
	}
	if name == "" {
		return fmt.Errorf("sqlguard: template name must not be empty")
	}
	g.mu.RLock()
	config := g.config
	_, exists := g.templates[name]
	g.mu.RUnlock()
	if exists {
		return fmt.Errorf("sqlguard: template %q is already registered", name)
	}

	template, err := compileTemplate(name, templateSQL, config)
	if err != nil {
		return err
	}

	g.mu.Lock()
	defer g.mu.Unlock()
	if _, exists := g.templates[name]; exists {
		return fmt.Errorf("sqlguard: template %q is already registered", name)
	}
	g.templates[name] = template
	return nil
}

// RegisterTemplate is an alias for Register.
func (g *Guard) RegisterTemplate(name, templateSQL string) error {
	return g.Register(name, templateSQL)
}

// Unregister removes a template. It is safe to call for a missing name.
func (g *Guard) Unregister(name string) {
	if g == nil {
		return
	}
	g.mu.Lock()
	delete(g.templates, name)
	g.mu.Unlock()
}

// Template returns the named compiled template without exposing mutable state.
func (g *Guard) Template(name string) (*Template, bool) {
	if g == nil {
		return nil, false
	}
	g.mu.RLock()
	defer g.mu.RUnlock()
	template, ok := g.templates[name]
	return template.clone(), ok
}

// Check validates runtimeSQL against a registered template. Unknown templates
// fail closed.
func (g *Guard) Check(name, runtimeSQL string) ValidationResult {
	if g == nil {
		return rejected(Finding{Code: CodeUnknownTemplate, Message: "nil guard"})
	}
	g.mu.RLock()
	template, ok := g.templates[name]
	g.mu.RUnlock()
	if !ok {
		return rejected(Finding{
			Code:    CodeUnknownTemplate,
			Message: fmt.Sprintf("template %q is not registered", name),
		})
	}
	return template.Check(runtimeSQL)
}

// Validate is an alias for Check.
func (g *Guard) Validate(name, runtimeSQL string) ValidationResult {
	return g.Check(name, runtimeSQL)
}
