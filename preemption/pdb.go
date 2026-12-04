package preemption

type PDBViolation struct {
	PDB                *PDB
	Name               string
	SelectedPods       int
	EvictedPods        int
	AllowedDisruptions int
	Violated           bool
}

func countMatchingPods(pods []*Pod, selector LabelSelector) int {
	count := 0
	for _, pod := range pods {
		if pod != nil && selector.Matches(pod.Labels) {
			count++
		}
	}
	return count
}

func EvaluatePDBs(pdbs []*PDB, victims []*Pod, clusterPods []*Pod) []PDBViolation {
	violations := make([]PDBViolation, 0, len(pdbs))
	for _, pdb := range pdbs {
		if pdb == nil {
			continue
		}
		selected := countMatchingPods(clusterPods, pdb.Selector)
		if pdb.ExpectedReplicas > selected {
			selected = pdb.ExpectedReplicas
		}
		evicted := countMatchingPods(victims, pdb.Selector)
		allowed := pdb.AllowedDisruptions(selected)
		violations = append(violations, PDBViolation{
			PDB:                pdb,
			Name:               pdb.Name,
			SelectedPods:       selected,
			EvictedPods:        evicted,
			AllowedDisruptions: allowed,
			Violated:           evicted > allowed,
		})
	}
	return violations
}

func CountPDBViolations(pdbs []*PDB, victims []*Pod, clusterPods []*Pod) int {
	count := 0
	for _, violation := range EvaluatePDBs(pdbs, victims, clusterPods) {
		if violation.Violated {
			count++
		}
	}
	return count
}

func pdbSensitiveVictims(pdbs []*PDB, victims []*Pod, clusterPods []*Pod) map[*Pod]bool {
	sensitive := make(map[*Pod]bool)
	for _, violation := range EvaluatePDBs(pdbs, victims, clusterPods) {
		if !violation.Violated {
			continue
		}
		for _, victim := range victims {
			if victim != nil && violation.PDB.Selector.Matches(victim.Labels) {
				sensitive[victim] = true
			}
		}
	}
	return sensitive
}
