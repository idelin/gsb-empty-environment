package chm

import (
	"encoding/json"
	"strings"
	"testing"
)

// TestReportJSONSerializes ensures reports and findings are JSON-serializable
// for the gateway's structured alert pipeline.
func TestReportJSONSerializes(t *testing.T) {
	img := buildValidCHM(t)
	rep := inspectCHM(t, img.data)
	payload, err := json.Marshal(rep)
	if err != nil {
		t.Fatalf("marshal clean report: %v", err)
	}
	var decoded map[string]any
	if err := json.Unmarshal(payload, &decoded); err != nil {
		t.Fatalf("unmarshal report: %v", err)
	}
	if decoded["clean"] != true {
		t.Fatalf("expected clean=true in JSON, got %v", decoded["clean"])
	}
	if hdr, ok := decoded["header"].(map[string]any); !ok || hdr["magic"] != "ITSF" {
		t.Fatalf("header JSON missing ITSF: %v", decoded["header"])
	}

	// An adversarial report must serialize its structured findings.
	bad := buildValidCHM(t)
	bad.patchU64(offItsfHS1Offset, 16)
	badRep := inspectCHM(t, bad.data)
	badJSON, err := json.Marshal(badRep)
	if err != nil {
		t.Fatalf("marshal adversarial report: %v", err)
	}
	if !strings.Contains(string(badJSON), string(CodeHeaderRegionOverlap)) {
		t.Fatalf("JSON output missing overlap code: %s", badJSON)
	}
	var roundTrip ChmReport
	if err := json.Unmarshal(badJSON, &roundTrip); err != nil {
		t.Fatalf("round-trip unmarshal: %v", err)
	}
	if !roundTrip.HasCode(CodeHeaderRegionOverlap) {
		t.Fatal("round-tripped report lost finding code")
	}
}
