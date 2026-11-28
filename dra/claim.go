package dra

import "fmt"

type compiledRequest struct {
	name           string
	admin          bool
	firstAvailable bool
	alts           []compiledAlternative
}

type compiledAlternative struct {
	name      string
	mode      AllocationMode
	count     int
	selectors []*Expression
}

type compiledConstraint struct {
	requests map[string]bool
	attr     string
	match    bool
}

type compiledClaim struct {
	name        string
	requests    []compiledRequest
	constraints []compiledConstraint
}

func compileClaim(claim *ResourceClaim) (*compiledClaim, error) {
	if claim == nil {
		return nil, invalid("nil resource claim")
	}
	cc := &compiledClaim{name: claim.Name}
	requestNames := make(map[string]bool, len(claim.Requests))

	for i := range claim.Requests {
		req := &claim.Requests[i]
		if req.Name == "" {
			return nil, invalid("claim %q request %d has an empty name", claim.Name, i)
		}
		if requestNames[req.Name] {
			return nil, invalid("claim %q has duplicate request name %q", claim.Name, req.Name)
		}
		requestNames[req.Name] = true

		cr := compiledRequest{
			name:           req.Name,
			admin:          req.AdminAccess,
			firstAvailable: len(req.FirstAvailable) > 0,
		}
		if len(req.FirstAvailable) > 0 {
			if req.AllocationMode != "" || req.Count != 0 || len(req.Selectors) > 0 {
				return nil, invalid("claim %q request %q: FirstAvailable cannot be combined with top-level allocationMode, count, or selectors",
					claim.Name, req.Name)
			}
			subNames := make(map[string]bool, len(req.FirstAvailable))
			for j := range req.FirstAvailable {
				sub := &req.FirstAvailable[j]
				name := sub.Name
				if name == "" {
					name = fmt.Sprintf("%s#%d", req.Name, j+1)
				}
				if subNames[name] {
					return nil, invalid("claim %q request %q: duplicate FirstAvailable name %q", claim.Name, req.Name, name)
				}
				subNames[name] = true
				alt, err := compileAlternative(claim.Name, req.Name, name, sub.AllocationMode, sub.Count, sub.Selectors)
				if err != nil {
					return nil, err
				}
				cr.alts = append(cr.alts, alt)
			}
		} else {
			alt, err := compileAlternative(claim.Name, req.Name, "", req.AllocationMode, req.Count, req.Selectors)
			if err != nil {
				return nil, err
			}
			cr.alts = append(cr.alts, alt)
		}
		cc.requests = append(cc.requests, cr)
	}

	for i := range claim.Constraints {
		con := &claim.Constraints[i]
		match := con.MatchAttribute != ""
		distinct := con.DistinctAttribute != ""
		if match == distinct {
			return nil, invalid("claim %q constraint %d: exactly one of matchAttribute and distinctAttribute is required", claim.Name, i)
		}
		attr := con.MatchAttribute
		if distinct {
			attr = con.DistinctAttribute
		}
		compiled := compiledConstraint{attr: attr, match: match}
		if len(con.Requests) == 0 {
			compiled.requests = make(map[string]bool, len(requestNames))
			for name := range requestNames {
				compiled.requests[name] = true
			}
		} else {
			compiled.requests = make(map[string]bool, len(con.Requests))
			for _, name := range con.Requests {
				if !requestNames[name] {
					return nil, invalid("claim %q constraint %d references unknown request %q", claim.Name, i, name)
				}
				compiled.requests[name] = true
			}
		}
		cc.constraints = append(cc.constraints, compiled)
	}
	return cc, nil
}

func compileAlternative(claimName, requestName, altName string, mode AllocationMode, count int, selectors []string) (compiledAlternative, error) {
	mode = mode.Normalized()
	switch mode {
	case ExactCount:
		if count < 1 {
			return compiledAlternative{}, invalid("claim %q request %q%s: ExactCount requires count >= 1, got %d",
				claimName, requestName, altLabel(altName), count)
		}
	case All:
		if count != 0 {
			return compiledAlternative{}, invalid("claim %q request %q%s: All requires count 0, got %d",
				claimName, requestName, altLabel(altName), count)
		}
	default:
		return compiledAlternative{}, invalid("claim %q request %q%s: unsupported allocation mode %q",
			claimName, requestName, altLabel(altName), mode)
	}
	compiled := compiledAlternative{name: altName, mode: mode, count: count}
	for i, source := range selectors {
		expr, err := CompileExpression(source)
		if err != nil {
			return compiledAlternative{}, fmt.Errorf("%w: claim %q request %q%s selector %d: %w",
				ErrInvalidInput, claimName, requestName, altLabel(altName), i, err)
		}
		compiled.selectors = append(compiled.selectors, expr)
	}
	return compiled, nil
}

func altLabel(name string) string {
	if name == "" {
		return ""
	}
	return " alternative " + name
}
