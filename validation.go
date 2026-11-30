package workflow

import (
	"encoding/json"
	"fmt"
	"sort"
	"strings"
)

// ValidationIssue identifies a problem in a workflow specification.
type ValidationIssue struct {
	Node    string `json:"node,omitempty"`
	Field   string `json:"field,omitempty"`
	Message string `json:"message"`
}

// ValidationError contains all statically detected specification errors.
type ValidationError struct {
	Issues []ValidationIssue `json:"issues"`
}

func (e *ValidationError) Error() string {
	if e == nil || len(e.Issues) == 0 {
		return "workflow validation failed"
	}
	parts := make([]string, 0, len(e.Issues))
	for _, issue := range e.Issues {
		location := issue.Node
		if issue.Field != "" {
			if location != "" {
				location += "."
			}
			location += issue.Field
		}
		if location != "" {
			parts = append(parts, location+": "+issue.Message)
		} else {
			parts = append(parts, issue.Message)
		}
	}
	return "workflow validation failed: " + strings.Join(parts, "; ")
}

type validationBuilder struct {
	issues []ValidationIssue
}

func (b *validationBuilder) add(node, field, message string) {
	b.issues = append(b.issues, ValidationIssue{Node: node, Field: field, Message: message})
}

// Validate performs static DAG and expression validation. Dependencies must be
// unique existing node names, the graph must be acyclic, predecessor
// expressions may only reference direct dependencies, conditional/output
// references must refer to existing ancestors, and template parameter
// placeholders must be declared.
func Validate(w *Workflow) error {
	normalized, err := normalizedWorkflow(w)
	if err != nil {
		return &ValidationError{Issues: []ValidationIssue{{Message: err.Error()}}}
	}
	builder := &validationBuilder{}
	nodes := make(map[string]Node, len(normalized.Nodes))

	for i, node := range normalized.Nodes {
		name := node.Name
		if name == "" {
			builder.add("", fmt.Sprintf("nodes[%d]", i), "node name is empty")
			continue
		}
		if _, exists := nodes[name]; exists {
			builder.add(name, "name", "duplicate node name")
			continue
		}
		nodes[name] = node
	}

	adjacency := make(map[string][]string, len(nodes))
	for _, node := range normalized.Nodes {
		if node.Name == "" {
			continue
		}
		seen := make(map[string]struct{}, len(node.Dependencies))
		for _, dep := range node.Dependencies {
			if dep == "" {
				builder.add(node.Name, "dependencies", "dependency name is empty")
				continue
			}
			if _, duplicate := seen[dep]; duplicate {
				builder.add(node.Name, "dependencies", fmt.Sprintf("duplicate dependency %q", dep))
				continue
			}
			seen[dep] = struct{}{}
			if dep == node.Name {
				builder.add(node.Name, "dependencies", "node depends on itself")
			}
			if _, exists := nodes[dep]; !exists {
				builder.add(node.Name, "dependencies", fmt.Sprintf("dangling dependency %q", dep))
				continue
			}
			adjacency[dep] = append(adjacency[dep], node.Name)
		}
	}

	if cycle := detectCycle(nodes, adjacency); len(cycle) > 0 {
		builder.add("", "graph", "dependency cycle detected: "+strings.Join(cycle, " -> "))
	}

	ancestors := make(map[string]map[string]struct{}, len(nodes))
	for name := range nodes {
		ancestors[name] = ancestorSet(name, nodes)
	}

	for _, node := range normalized.Nodes {
		if node.Name == "" {
			continue
		}
		if node.Template != "" {
			if _, exists := normalized.Templates[node.Template]; !exists {
				builder.add(node.Name, "template", fmt.Sprintf("unknown template %q", node.Template))
			} else if template := normalized.Templates[node.Template]; len(template.Parameters) > 0 {
				for argument := range mergedStringMap(node.Parameters, node.Arguments) {
					if _, declared := template.Parameters[argument]; !declared {
						builder.add(node.Name, "parameters", fmt.Sprintf("template %q has no parameter %q", node.Template, argument))
					}
				}
			}
		}

		if expression := node.DependencyExpression; expression != "" {
			parsed, err := ParseExpression(expression)
			if err != nil {
				builder.add(node.Name, "dependencyExpression", err.Error())
			} else {
				validateExpressionReferences(builder, node, "dependencyExpression", parsed, nodes, normalized.Parameters, ancestors[node.Name], true)
			}
		}
		if condition := node.When; condition != "" {
			parsed, err := ParseExpression(condition)
			if err != nil {
				builder.add(node.Name, "when", err.Error())
			} else {
				validateExpressionReferences(builder, node, "when", parsed, nodes, normalized.Parameters, ancestors[node.Name], false)
			}
		}
		if param := node.WithParam; param != "" {
			validateWithParam(builder, node, normalized.Parameters, nodes, ancestors[node.Name])
		}
		for key, value := range node.Parameters {
			validatePlaceholders(builder, node, "parameters."+key, value, normalized.Parameters, nodes, ancestors[node.Name])
		}
		for key, value := range node.Arguments {
			validatePlaceholders(builder, node, "arguments."+key, value, normalized.Parameters, nodes, ancestors[node.Name])
		}
	}

	if len(builder.issues) > 0 {
		return &ValidationError{Issues: builder.issues}
	}
	return nil
}

// Validate is the method form of the package-level validator.
func (w *Workflow) Validate() error {
	return Validate(w)
}

// TopologicalOrder is the method form of the deterministic topo helper.
func (w *Workflow) TopologicalOrder() ([]string, error) {
	return TopologicalOrder(w)
}

func validateWithParam(builder *validationBuilder, node Node, parameters map[string]interface{}, nodes map[string]Node, ancestors map[string]struct{}) {
	text := strings.TrimSpace(node.WithParam)
	if strings.HasPrefix(text, "[") {
		var items []interface{}
		if err := json.Unmarshal([]byte(text), &items); err != nil {
			builder.add(node.Name, "withParam", "invalid JSON array: "+err.Error())
		}
		return
	}
	parsed, err := ParseExpression(text)
	if err != nil {
		builder.add(node.Name, "withParam", err.Error())
		return
	}
	validateExpressionReferences(builder, node, "withParam", parsed, nodes, parameters, ancestors, false)
}

func validateExpressionReferences(
	builder *validationBuilder,
	node Node,
	field string,
	expression *Expression,
	nodes map[string]Node,
	parameters map[string]interface{},
	ancestors map[string]struct{},
	dependencyExpression bool,
) {
	for _, reference := range expression.References() {
		kind, name, err := classifyReference(reference, nodes, parameters, node.Parameters)
		if err != nil {
			builder.add(node.Name, field, err.Error())
			continue
		}
		switch kind {
		case referenceNode:
			if _, exists := nodes[name]; !exists {
				builder.add(node.Name, field, fmt.Sprintf("reference to unknown node %q", name))
				continue
			}
			if dependencyExpression {
				if !containsString(node.Dependencies, name) {
					builder.add(node.Name, field, fmt.Sprintf("node reference %q is not a direct dependency", name))
				}
				if segments, err := splitExpressionPath(reference); err == nil {
					if len(segments) >= 2 && (segments[0] == "tasks" || segments[0] == "steps") {
						segments = segments[1:]
					}
					if len(segments) > 1 {
						if _, state := parseStateName(segments[1]); !state {
							builder.add(node.Name, field, fmt.Sprintf("node reference %q must use a node state", reference))
						}
					}
				}
			} else {
				if _, ancestor := ancestors[name]; !ancestor {
					builder.add(node.Name, field, fmt.Sprintf("node reference %q is not an ancestor", name))
				}
			}
		case referenceParameter:
			if name == "" {
				continue
			}
			if _, exists := parameters[name]; !exists {
				if _, nodeLocal := node.Parameters[name]; !nodeLocal {
					builder.add(node.Name, field, fmt.Sprintf("reference to undeclared parameter %q", name))
				}
			}
		}
	}
}

func validatePlaceholders(
	builder *validationBuilder,
	node Node,
	field string,
	value string,
	parameters map[string]interface{},
	nodes map[string]Node,
	ancestors map[string]struct{},
) {
	for _, body := range templatePlaceholders(value) {
		parsed, err := ParseExpression(body)
		if err != nil {
			builder.add(node.Name, field, "invalid template expression: "+err.Error())
			continue
		}
		validateExpressionReferences(builder, node, field, parsed, nodes, parameters, ancestors, false)
	}
}

func templatePlaceholders(value string) []string {
	result := make([]string, 0)
	for {
		start := strings.Index(value, "{{")
		if start < 0 {
			break
		}
		value = value[start+2:]
		end := strings.Index(value, "}}")
		if end < 0 {
			break
		}
		body := strings.TrimSpace(value[:end])
		if body != "" {
			result = append(result, body)
		}
		value = value[end+2:]
	}
	return result
}

type referenceKind int

const (
	referenceLiteral referenceKind = iota
	referenceNode
	referenceParameter
)

func classifyReference(reference string, nodes map[string]Node, parameters map[string]interface{}, nodeParameters map[string]string) (referenceKind, string, error) {
	segments, err := splitExpressionPath(reference)
	if err != nil {
		return referenceLiteral, "", err
	}
	if len(segments) == 0 {
		return referenceLiteral, "", fmt.Errorf("empty reference")
	}
	if segments[0] == "tasks" || segments[0] == "steps" {
		if len(segments) < 2 {
			return referenceLiteral, "", fmt.Errorf("incomplete task reference %q", reference)
		}
		segments = segments[1:]
	}
	if segments[0] == "workflow" {
		if len(segments) < 2 {
			return referenceLiteral, "", fmt.Errorf("incomplete workflow reference %q", reference)
		}
		if segments[1] != "parameters" && segments[1] != "params" {
			return referenceLiteral, "", fmt.Errorf("unsupported workflow reference %q", reference)
		}
		if len(segments) < 3 {
			return referenceParameter, "", nil
		}
		return referenceParameter, segments[2], nil
	}
	if segments[0] == "params" || segments[0] == "parameters" {
		if len(segments) < 2 {
			return referenceParameter, "", nil
		}
		return referenceParameter, segments[1], nil
	}
	if _, exists := nodes[segments[0]]; exists {
		return referenceNode, segments[0], nil
	}
	if len(segments) > 1 {
		if _, state := parseStateName(segments[1]); state {
			return referenceNode, segments[0], nil
		}
	}
	if _, exists := parameters[segments[0]]; exists {
		return referenceParameter, segments[0], nil
	}
	if _, exists := nodeParameters[segments[0]]; exists {
		return referenceParameter, segments[0], nil
	}
	if len(segments) == 1 {
		return referenceLiteral, segments[0], nil
	}
	return referenceLiteral, "", fmt.Errorf("unresolved dotted reference %q", reference)
}

func ancestorSet(name string, nodes map[string]Node) map[string]struct{} {
	out := make(map[string]struct{})
	var visit func(string)
	visit = func(current string) {
		node, exists := nodes[current]
		if !exists {
			return
		}
		for _, dep := range node.Dependencies {
			if _, seen := out[dep]; seen {
				continue
			}
			out[dep] = struct{}{}
			visit(dep)
		}
	}
	visit(name)
	return out
}

func detectCycle(nodes map[string]Node, adjacency map[string][]string) []string {
	indegree := make(map[string]int, len(nodes))
	for name := range nodes {
		indegree[name] = 0
	}
	for _, successors := range adjacency {
		for _, successor := range successors {
			indegree[successor]++
		}
	}
	queue := make([]string, 0, len(nodes))
	for name, degree := range indegree {
		if degree == 0 {
			queue = append(queue, name)
		}
	}
	sort.Strings(queue)
	processed := 0
	for len(queue) > 0 {
		current := queue[0]
		queue = queue[1:]
		processed++
		for _, successor := range adjacency[current] {
			indegree[successor]--
			if indegree[successor] == 0 {
				queue = append(queue, successor)
				sort.Strings(queue)
			}
		}
	}
	if processed == len(nodes) {
		return nil
	}
	blocked := make([]string, 0)
	for name, degree := range indegree {
		if degree > 0 {
			blocked = append(blocked, name)
		}
	}
	sort.Strings(blocked)
	if len(blocked) == 0 {
		return []string{"unknown"}
	}
	return blocked
}

// TopologicalOrder returns a deterministic topological ordering. Ties are
// broken by topological depth and then node name. Validation is performed
// first; the returned order is the same order used for dispatch prioritization.
func TopologicalOrder(w *Workflow) ([]string, error) {
	if err := Validate(w); err != nil {
		return nil, err
	}
	normalized, _ := normalizedWorkflow(w)
	nodes := make(map[string]Node, len(normalized.Nodes))
	for _, node := range normalized.Nodes {
		nodes[node.Name] = node
	}
	depths := make(map[string]int, len(nodes))
	var depth func(string) int
	depth = func(name string) int {
		if value, seen := depths[name]; seen {
			return value
		}
		value := 0
		for _, dep := range nodes[name].Dependencies {
			if candidate := depth(dep) + 1; candidate > value {
				value = candidate
			}
		}
		depths[name] = value
		return value
	}
	for name := range nodes {
		depth(name)
	}
	order := make([]string, 0, len(nodes))
	for name := range nodes {
		order = append(order, name)
	}
	sort.Slice(order, func(i, j int) bool {
		if depths[order[i]] != depths[order[j]] {
			return depths[order[i]] < depths[order[j]]
		}
		return order[i] < order[j]
	})
	return order, nil
}

func containsString(values []string, target string) bool {
	for _, value := range values {
		if value == target {
			return true
		}
	}
	return false
}

func mergedStringMap(values ...map[string]string) map[string]string {
	result := make(map[string]string)
	for _, value := range values {
		for key, item := range value {
			result[key] = item
		}
	}
	return result
}
