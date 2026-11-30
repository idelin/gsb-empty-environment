// Package recovery is documented in types.go. This file hosts the
// importable walkthrough for the isolated execution host.
//
// Typical use:
//
//	m, _ := recovery.ModelByName(recovery.ScenarioLostAck)
//	result := recovery.Solve(m.Model)
//	if !result.Feasible {
//		// result.Witness explains why no common public first move exists.
//	}
//	cert, _ := recovery.BuildCertificate(m.Model, result)
//	if err := m.Model.Verify(cert); err != nil {
//		// The certificate was tampered with or belongs to another model.
//	}
//
// A custom host model is built directly from World, FrameGoal and LineState
// values. The planner never reads SecretTaskEnded while choosing a move:
// Action has no hidden-state field and LegalActions groups outcomes solely by
// public Observation values.
package recovery

// ExampleWalkthrough is a compile-time usage sketch. It is kept as a function
// so external hosts can copy the call sequence without an example runner.
func ExampleWalkthrough() (string, error) {
	entry, ok := ModelByName(ScenarioLostAck)
	if !ok {
		return "", ErrUnknownLine
	}
	result := Solve(entry.Model)
	cert, err := BuildCertificate(entry.Model, result)
	if err != nil {
		return "", err
	}
	if err := entry.Model.Verify(cert); err != nil {
		return "", err
	}
	data, err := cert.MarshalJSON()
	if err != nil {
		return "", err
	}
	return string(data), nil
}
