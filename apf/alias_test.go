package apf_test

import (
	"testing"
	"time"

	apf "prescreen.local/ps-6ab5742fca/apf"
)

// TestAPFAliasImportPathSmoke verifies the conventional .../apf import path
// re-exports the full API and runs an end-to-end virtual schedule.
func TestAPFAliasImportPathSmoke(t *testing.T) {
	s, err := apf.NewScheduler(apf.Config{
		Schemas: []apf.FlowSchema{{
			Name: "all", MatchingPrecedence: 1, PriorityLevel: "lv",
			Rules: []apf.PolicyRule{{
				Subjects:      []apf.Subject{{Kind: apf.SubjectUser, Name: "*"}},
				ResourceRules: []apf.ResourceRule{{}},
			}},
			Distinguisher: &apf.FlowDistinguisherMethod{Type: apf.DistinguisherByUser},
		}},
		Levels: []apf.PriorityLevelConfig{{
			Name: "lv", NominalSeats: 2,
			Queuing: apf.QueuingConfig{Queues: 4, HandSize: 2, QueueLengthLimit: 10},
		}},
	})
	if err != nil {
		t.Fatal(err)
	}
	h1, err := s.Admit(apf.Request{Username: "a", WorkEstimate: 10 * time.Millisecond})
	if err != nil {
		t.Fatal(err)
	}
	h2, err := s.Admit(apf.Request{Username: "b", WorkEstimate: 10 * time.Millisecond})
	if err != nil {
		t.Fatal(err)
	}
	h3, err := s.Admit(apf.Request{Username: "c", WorkEstimate: 10 * time.Millisecond})
	if err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 100; i++ {
		if h1.Info().Terminal() && h2.Info().Terminal() && h3.Info().Terminal() {
			break
		}
		s.Advance(5 * time.Millisecond)
	}
	for _, h := range []*apf.Handle{h1, h2, h3} {
		if info := h.Info(); info.State != apf.StateCompleted {
			t.Fatalf("alias smoke request %d state=%s", info.ID, info.State)
		}
	}
	if _, err := apf.NewShardSelector(4, 2, 1); err != nil {
		t.Fatal(err)
	}
}
