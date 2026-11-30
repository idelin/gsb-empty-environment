package workflow_test

import (
	"strings"
	"testing"

	workflow "prescreen.local/ps-2d02c46368"
)

func TestValidateRejectsCycleAndDanglingDependencies(t *testing.T) {
	cycle := &workflow.Workflow{Nodes: []workflow.Node{
		{Name: "A", Dependencies: []string{"C"}},
		{Name: "B", Dependencies: []string{"A"}},
		{Name: "C", Dependencies: []string{"B"}},
	}}
	if err := workflow.Validate(cycle); err == nil || !strings.Contains(err.Error(), "cycle") {
		t.Fatalf("cycle validation error = %v", err)
	}

	dangling := &workflow.Workflow{Nodes: []workflow.Node{
		{Name: "A", Dependencies: []string{"missing"}},
	}}
	if err := workflow.Validate(dangling); err == nil || !strings.Contains(err.Error(), "dangling dependency") {
		t.Fatalf("dangling validation error = %v", err)
	}

	unknownExpressionNode := &workflow.Workflow{Nodes: []workflow.Node{
		{Name: "A"},
		{Name: "B", Dependencies: []string{"A"}, DependencyExpression: "A.Succeeded && Ghost.Succeeded"},
	}}
	if err := workflow.Validate(unknownExpressionNode); err == nil || !strings.Contains(err.Error(), "unknown node") {
		t.Fatalf("unknown expression node validation error = %v", err)
	}

	unknownState := &workflow.Workflow{Nodes: []workflow.Node{
		{Name: "A"},
		{Name: "B", Dependencies: []string{"A"}, DependencyExpression: "A.Suceeded"},
	}}
	if err := workflow.Validate(unknownState); err == nil || !strings.Contains(err.Error(), "must use a node state") {
		t.Fatalf("unknown state validation error = %v", err)
	}
}

func TestValidateTemplateParameterReferences(t *testing.T) {
	spec := &workflow.Workflow{
		Parameters: map[string]interface{}{"enabled": true},
		Nodes: []workflow.Node{
			{Name: "A", When: "{{params.enabled}}"},
			{Name: "B", Parameters: map[string]string{"message": "{{params.missing}}"}},
		},
	}
	if err := workflow.Validate(spec); err == nil || !strings.Contains(err.Error(), "undeclared parameter") {
		t.Fatalf("missing parameter validation error = %v", err)
	}

	spec.Parameters["missing"] = "declared"
	if err := workflow.Validate(spec); err != nil {
		t.Fatalf("declared parameters should validate: %v", err)
	}

	templateSpec := &workflow.Workflow{
		Templates: map[string]workflow.Template{
			"tmpl": {Name: "tmpl", Parameters: map[string]interface{}{"message": nil}},
		},
		Nodes: []workflow.Node{
			{Name: "A", Template: "tmpl", Parameters: map[string]string{"unknown": "x"}},
		},
	}
	if err := workflow.Validate(templateSpec); err == nil || !strings.Contains(err.Error(), "has no parameter") {
		t.Fatalf("unknown template parameter validation error = %v", err)
	}
}

func TestTopologicalOrderIsDeterministic(t *testing.T) {
	spec := &workflow.Workflow{Nodes: []workflow.Node{
		{Name: "D", Dependencies: []string{"B", "C"}},
		{Name: "C", Dependencies: []string{"A"}},
		{Name: "B", Dependencies: []string{"A"}},
		{Name: "A"},
	}}
	first, err := workflow.TopologicalOrder(spec)
	if err != nil {
		t.Fatal(err)
	}
	second, err := workflow.TopologicalOrder(spec)
	if err != nil {
		t.Fatal(err)
	}
	if strings.Join(first, ",") != strings.Join(second, ",") {
		t.Fatalf("non-deterministic order: %v vs %v", first, second)
	}
	if first[0] != "A" || first[len(first)-1] != "D" {
		t.Fatalf("unexpected topological order: %v", first)
	}
}

func TestDependenciesCanBeInferredFromExpression(t *testing.T) {
	spec := &workflow.Workflow{Nodes: []workflow.Node{
		{Name: "A"},
		{Name: "B", DependencyExpression: "A.Succeeded"},
	}}
	if err := workflow.Validate(spec); err != nil {
		t.Fatalf("inferred dependency should validate: %v", err)
	}
	order, err := workflow.TopologicalOrder(spec)
	if err != nil {
		t.Fatal(err)
	}
	if len(order) != 2 || order[0] != "A" || order[1] != "B" {
		t.Fatalf("unexpected inferred order: %v", order)
	}
}
