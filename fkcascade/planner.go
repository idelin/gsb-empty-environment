package fkcascade

import (
	"fmt"
	"sort"
	"strconv"
)

type keyEventKind int

const (
	eventDelete keyEventKind = iota
	eventUpdate
)

// PlannedMutation is one ordered mutation in an evaluated plan or result.
type PlannedMutation struct {
	Table   string
	RowID   RowID
	Kind    MutationKind
	Changes map[string]any
	// Paths are human-readable provenance chains explaining why the mutation
	// was demanded (root statement operation or cascade path).
	Paths []string
	// Root is true for mutations directly supplied by the Statement.
	Root bool
}

// Plan is the evaluated cascade closure in deterministic application order.
type Plan struct {
	// Mutations is the ordered list: root operations in submission order
	// followed by cascade demands in breadth-first discovery order. Parent
	// mutations always precede the cascade mutations they trigger.
	Mutations []PlannedMutation
}

type planOp struct {
	key       string
	table     string
	id        RowID
	kind      MutationKind
	values    map[string]any // insert payload
	changes   map[string]any // merged update column values
	paths     []string
	order     int
	root      bool
	processed bool
}

func opKey(table string, id RowID) string {
	return table + "\x00" + strconv.FormatInt(int64(id), 10)
}

// planner computes the cascade closure as a fixed point over the FK graph.
// A single ledger entry exists per (table, RowID); every demand merges into
// it. The worklist is iterative (never recursive), so self-reference and
// ring graphs of arbitrary depth terminate and cannot overflow the stack.
type planner struct {
	schema *Schema
	state  map[string]*tableStore
	ledger map[string]*planOp
	queue  []*planOp
	queued map[string]bool
	seq    int
}

func newPlanner(schema *Schema, state map[string]*tableStore) *planner {
	return &planner{
		schema: schema,
		state:  state,
		ledger: make(map[string]*planOp),
		queued: make(map[string]bool),
	}
}

func (p *planner) enqueue(op *planOp) {
	if !p.queued[op.key] {
		p.queue = append(p.queue, op)
		p.queued[op.key] = true
	}
}

func (p *planner) addRoot(r rootOp) *planOp {
	op := &planOp{
		key:   opKey(r.table, r.id),
		table: r.table,
		id:    r.id,
		order: p.seq,
		root:  true,
		paths: []string{rootTrace(r)},
	}
	p.seq++
	switch r.kind {
	case rootInsert:
		op.kind = MutationInsert
		op.values = cloneValues(r.values)
	case rootDelete:
		op.kind = MutationDelete
	case rootUpdate:
		op.kind = MutationUpdate
		op.changes = cloneValues(r.changes)
	}
	p.ledger[op.key] = op
	p.enqueue(op)
	return op
}

func rootTrace(r rootOp) string {
	switch r.kind {
	case rootInsert:
		return fmt.Sprintf("ROOT INSERT %s#%d", r.table, r.id)
	case rootDelete:
		return fmt.Sprintf("ROOT DELETE %s#%d", r.table, r.id)
	default:
		return fmt.Sprintf("ROOT UPDATE %s#%d %v", r.table, r.id, r.changes)
	}
}

// addDemand merges a cascade-generated demand into the ledger. It returns a
// *ConflictError when the new demand is incompatible with the merged one.
func (p *planner) addDemand(table string, id RowID, kind MutationKind, changes map[string]any, trace string) error {
	key := opKey(table, id)
	op, exists := p.ledger[key]
	if !exists {
		op = &planOp{
			key:     key,
			table:   table,
			id:      id,
			kind:    kind,
			order:   p.seq,
			paths:   []string{trace},
			changes: cloneValues(changes),
		}
		p.seq++
		p.ledger[key] = op
		p.enqueue(op)
		return nil
	}
	return p.mergeDemand(op, kind, changes, trace)
}

func (p *planner) mergeDemand(op *planOp, kind MutationKind, changes map[string]any, trace string) error {
	switch {
	case kind == MutationDelete && op.kind == MutationDelete:
		op.paths = append(op.paths, trace)
		return nil
	case kind == MutationUpdate && op.kind == MutationUpdate:
		dirty := false
		for col, val := range changes {
			existing, present := op.changes[col]
			if present {
				if !valuesEqual(existing, val) {
					return &ConflictError{
						Table: op.table, RowID: op.id,
						Existing: append([]string(nil), op.paths...),
						Incoming: trace,
						Detail:   fmt.Sprintf("column %q is demanded with incompatible values %v and %v", col, existing, val),
					}
				}
				continue
			}
			if op.changes == nil {
				op.changes = make(map[string]any)
			}
			op.changes[col] = val
			dirty = true
		}
		op.paths = append(op.paths, trace)
		// The merged update gained a new column change. Re-enqueue the entry
		// whenever it is not already waiting in the queue: if it was already
		// processed, or is currently being processed (self-cycle merge), this
		// re-runs propagation with the merged key state so the closure reaches
		// a true fixed point. Discovery reads the immutable snapshot, so
		// re-propagation only re-merges identical demands and terminates.
		if dirty {
			p.enqueue(op)
		}
		return nil
	case kind == MutationDelete && op.kind == MutationUpdate:
		return &ConflictError{
			Table: op.table, RowID: op.id,
			Existing: append([]string(nil), op.paths...),
			Incoming: trace,
			Detail:   "one graph path demands DELETE while another demands UPDATE on the same row",
		}
	case kind == MutationUpdate && op.kind == MutationDelete:
		return &ConflictError{
			Table: op.table, RowID: op.id,
			Existing: append([]string(nil), op.paths...),
			Incoming: trace,
			Detail:   "one graph path demands UPDATE while another demands DELETE on the same row",
		}
	default:
		return &ConflictError{
			Table: op.table, RowID: op.id,
			Existing: append([]string(nil), op.paths...),
			Incoming: trace,
			Detail:   fmt.Sprintf("incompatible mutation kinds %s and %s on the same row", op.kind, kind),
		}
	}
}

// build runs the worklist to fixed point and returns ops in application order.
func (p *planner) build(roots []rootOp) ([]*planOp, error) {
	for _, r := range roots {
		p.addRoot(r)
	}
	for len(p.queue) > 0 {
		op := p.queue[0]
		p.queue = p.queue[1:]
		p.queued[op.key] = false
		if op.kind == MutationInsert {
			op.processed = true
			continue
		}
		if err := p.propagate(op); err != nil {
			return nil, err
		}
		op.processed = true
	}
	ops := make([]*planOp, 0, len(p.ledger))
	for _, op := range p.ledger {
		ops = append(ops, op)
	}
	sort.SliceStable(ops, func(i, j int) bool { return ops[i].order < ops[j].order })
	return ops, nil
}

// propagate walks every incoming FK edge of op's table and dispatches the
// configured referential action to matching child rows.
func (p *planner) propagate(op *planOp) error {
	ts := p.state[op.table]
	if ts == nil {
		return &NotFoundError{Table: op.table, Kind: "table"}
	}
	row := ts.rows[op.id]
	if row == nil {
		return &NotFoundError{Table: op.table, RowID: op.id, Kind: "row"}
	}
	for _, fk := range p.schema.incoming[op.table] {
		switch op.kind {
		case MutationDelete:
			oldVals := pickColumns(row.Values, fk.RefColumns)
			if err := p.dispatch(fk, eventDelete, oldVals, nil, op); err != nil {
				return err
			}
		case MutationUpdate:
			oldVals := pickColumns(row.Values, fk.RefColumns)
			newVals := make([]any, len(fk.RefColumns))
			changed := false
			for i, col := range fk.RefColumns {
				v := oldVals[i]
				if nv, ok := op.changes[col]; ok {
					v = nv
				}
				newVals[i] = v
				if !valuesEqual(oldVals[i], newVals[i]) {
					changed = true
				}
			}
			if !changed {
				continue
			}
			if err := p.dispatch(fk, eventUpdate, oldVals, newVals, op); err != nil {
				return err
			}
		}
	}
	return nil
}

func (p *planner) dispatch(fk *ForeignKey, event keyEventKind, oldVals, newVals []any, from *planOp) error {
	action := fk.actionForEvent(event)
	trigger := "ON DELETE"
	if event == eventUpdate {
		trigger = "ON UPDATE"
	}
	children := findReferencingRows(fk, oldVals, p.state)
	for _, child := range children {
		trace := fmt.Sprintf("%s --[%s %s: %s(%s) matched parent key %s]--> %s#%d",
			from.paths[0], trigger, action, fk.Table, joinColNames(fk.Columns), formatKey(oldVals), fk.Table, child.ID)
		switch action {
		case ActionCascade:
			if event == eventDelete {
				if err := p.addDemand(fk.Table, child.ID, MutationDelete, nil, trace); err != nil {
					return err
				}
			} else {
				changes := make(map[string]any, len(fk.Columns))
				for i, col := range fk.Columns {
					changes[col] = newVals[i]
				}
				if err := p.addDemand(fk.Table, child.ID, MutationUpdate, changes, trace); err != nil {
					return err
				}
			}
		case ActionSetNull:
			changes := make(map[string]any, len(fk.Columns))
			for _, col := range fk.Columns {
				changes[col] = nil
			}
			if err := p.addDemand(fk.Table, child.ID, MutationUpdate, changes, trace); err != nil {
				return err
			}
		case ActionSetDefault:
			changes := make(map[string]any, len(fk.Columns))
			for i, col := range fk.Columns {
				changes[col] = fk.Defaults[i]
			}
			if err := p.addDemand(fk.Table, child.ID, MutationUpdate, changes, trace); err != nil {
				return err
			}
		case ActionRestrict, ActionNoAction:
			// No cascade demand is generated. RESTRICT is enforced by the
			// executor's immediate check at application time; NO ACTION is
			// enforced by validateFinal at statement end.
		}
	}
	return nil
}

func planFromOps(ops []*planOp) *Plan {
	plan := &Plan{Mutations: make([]PlannedMutation, 0, len(ops))}
	for _, op := range ops {
		pm := PlannedMutation{
			Table:   op.table,
			RowID:   op.id,
			Kind:    op.kind,
			Changes: cloneValues(op.changes),
			Paths:   append([]string(nil), op.paths...),
			Root:    op.root,
		}
		if op.kind == MutationInsert {
			pm.Changes = cloneValues(op.values)
		}
		plan.Mutations = append(plan.Mutations, pm)
	}
	return plan
}
