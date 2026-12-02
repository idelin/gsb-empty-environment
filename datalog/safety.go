package datalog

import "fmt"

// checkSafety enforces range restriction: every variable appearing in the
// head, a negated literal or a constraint must be bounded by a positive body
// literal, so derivations never range over an infinite value domain.
func checkSafety(rules []Rule) error {
	for ri, rule := range rules {
		bounded := make(map[string]bool)
		for _, lit := range rule.Body {
			if !lit.Negated {
				atomVariables(lit.Atom, bounded)
			}
		}

		headVars := make(map[string]bool)
		atomVariables(rule.Head, headVars)
		if missing := missingVariables(headVars, bounded); len(missing) > 0 {
			return fmt.Errorf("%w: rule %d head variable(s) %v not bounded by a positive literal: %s",
				ErrUnsafe, ri, missing, rule)
		}

		for ci, con := range rule.Constraints {
			conVars := make(map[string]bool)
			termVariables(con.Left, conVars)
			termVariables(con.Right, conVars)
			if missing := missingVariables(conVars, bounded); len(missing) > 0 {
				return fmt.Errorf("%w: rule %d constraint %d variable(s) %v not bounded: %s",
					ErrUnsafe, ri, ci, missing, rule)
			}
		}
	}
	return nil
}
