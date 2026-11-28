package dra

import (
	"encoding/json"
	"reflect"
	"strings"
	"testing"
)

func TestJSONClaimRoundTrip(t *testing.T) {
	claim := &ResourceClaim{
		Name: "round-trip",
		Requests: []Request{
			{
				Name:      "a",
				Count:     1,
				Selectors: []string{`model == "A100"`},
			},
			{
				Name:        "b",
				AdminAccess: true,
				FirstAvailable: []SubRequest{
					{Name: "first", AllocationMode: All, Selectors: []string{`driver >= semver("550.0.0")`}},
					{Name: "second", Count: 1},
				},
			},
		},
		Constraints: []Constraint{
			{Requests: []string{"a", "b"}, MatchAttribute: "nvlink.domain"},
			{DistinctAttribute: "card"},
		},
	}
	encoded, err := json.Marshal(claim)
	if err != nil {
		t.Fatalf("Marshal() error: %v", err)
	}
	var decoded ResourceClaim
	if err := json.Unmarshal(encoded, &decoded); err != nil {
		t.Fatalf("Unmarshal() error: %v", err)
	}
	if !reflect.DeepEqual(&decoded, claim) {
		t.Fatalf("round trip mismatch:\n got %+v\nwant %+v", &decoded, claim)
	}
}

func TestJSONAttributeKinds(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool: "gpu",
			Devices: []Device{{
				Name: "gpu0",
				Attributes: map[string]Attribute{
					"model":  StringAttr("A100"),
					"memory": IntAttr(80),
					"ok":     BoolAttr(false),
					"driver": SemverAttr("550.54.14"),
				},
			}},
		}},
	}
	encoded, err := json.Marshal(node)
	if err != nil {
		t.Fatalf("Marshal() error: %v", err)
	}
	var decoded Node
	if err := json.Unmarshal(encoded, &decoded); err != nil {
		t.Fatalf("Unmarshal() error: %v", err)
	}
	if !reflect.DeepEqual(decoded, node) {
		t.Fatalf("round trip mismatch:\n got %+v\nwant %+v", decoded, node)
	}
}

func TestJSONResultShape(t *testing.T) {
	node := Node{
		Name: "n1",
		Slices: []ResourceSlice{{
			Pool:           "gpu",
			SharedCounters: map[string]int64{"compute": 4},
			Devices: []Device{{
				Name:             "gpu0",
				ConsumesCounters: map[string]int64{"compute": 1},
			}},
		}},
	}
	claim := &ResourceClaim{Name: "json", Requests: []Request{{Name: "gpu", Count: 1}}}
	result, err := SolveNode(node, claim, nil)
	if err != nil {
		t.Fatalf("SolveNode() error: %v", err)
	}
	encoded, err := json.Marshal(result)
	if err != nil {
		t.Fatalf("Marshal() error: %v", err)
	}
	text := string(encoded)
	for _, want := range []string{`"pool":"gpu"`, `"device":"gpu0"`, `"counter":"compute"`, `"remaining":3`} {
		if !strings.Contains(text, want) {
			t.Fatalf("result JSON %s does not contain %s", text, want)
		}
	}
}
