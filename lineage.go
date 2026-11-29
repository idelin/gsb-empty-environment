package ownership

import "sort"

func estimateLineageBytes(spec TaskSpec) int64 {
	if spec.LineageBytes > 0 {
		return spec.LineageBytes
	}
	bytes := int64(64 + len(spec.ID) + len(spec.Name))
	bytes += int64(16 * (len(spec.Inputs) + len(spec.Outputs)))
	return bytes
}

func distinctInputs(inputs []ObjectID) []ObjectID {
	if len(inputs) == 0 {
		return nil
	}
	seen := make(map[ObjectID]struct{}, len(inputs))
	out := make([]ObjectID, 0, len(inputs))
	for _, id := range inputs {
		if _, ok := seen[id]; ok {
			continue
		}
		seen[id] = struct{}{}
		out = append(out, id)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

func (e *Engine) registerLineageLocked(t *taskState) *lineageEntry {
	entry := &lineageEntry{
		active:  true,
		task:    t,
		spec:    t.spec,
		inputs:  distinctInputs(t.spec.Inputs),
		outputs: append([]ObjectID(nil), t.spec.Outputs...),
		bytes:   estimateLineageBytes(t.spec),
		seq:     e.nextSeqLocked(),
		holders: len(t.spec.Outputs),
	}
	e.lineageEntries[t.id] = entry
	e.lineageUsed += entry.bytes
	for _, out := range entry.outputs {
		e.lineageByOutput[out] = entry
		if ob := e.objects[out]; ob != nil {
			ob.entry = entry
		}
	}
	for _, in := range entry.inputs {
		if ob := e.objects[in]; ob != nil && ob.alive {
			ob.refs.add(RefLineage, 1)
		}
	}
	g := &gcQueue{e: e}
	e.enforceBudgetLocked(g)
	g.run()
	return entry
}

func (e *Engine) enforceBudgetLocked(g *gcQueue) {
	if e.lineageBudget <= 0 {
		return
	}
	for e.lineageUsed > e.lineageBudget {
		victim := e.oldestEvictableLocked()
		if victim == nil {
			break
		}
		e.dropLineageLocked(victim, true, g)
		// Materialize cascade collection before choosing the next FIFO victim.
		g.run()
	}
}

func (e *Engine) oldestEvictableLocked() *lineageEntry {
	var oldest *lineageEntry
	for _, entry := range e.lineageEntries {
		if !entry.active || entry.pinned > 0 {
			continue
		}
		if oldest == nil || entry.seq < oldest.seq {
			oldest = entry
		}
	}
	return oldest
}

func (e *Engine) dropLineageLocked(entry *lineageEntry, trimmed bool, g *gcQueue) {
	if entry == nil || !entry.active {
		return
	}
	entry.active = false
	e.lineageUsed -= entry.bytes
	if e.lineageUsed < 0 {
		e.lineageUsed = 0
	}
	if e.lineageEntries[entry.task.id] == entry {
		delete(e.lineageEntries, entry.task.id)
	}
	for _, out := range entry.outputs {
		if e.lineageByOutput[out] == entry {
			delete(e.lineageByOutput, out)
		}
		if ob := e.objects[out]; ob != nil && ob.entry == entry {
			ob.entry = nil
			if trimmed && ob.alive {
				ob.lineageTrimmed = true
				ob.lineageErr = &LineageBudgetError{
					Object:   out,
					Required: entry.bytes,
					Used:     e.lineageUsed,
					Budget:   e.lineageBudget,
				}
			}
		}
	}
	if trimmed {
		entry.task.lineageTrimmed = true
	}
	entry.holders = 0
	for _, in := range entry.inputs {
		if ob := e.objects[in]; ob != nil && ob.alive {
			e.decRefLocked(ob, RefLineage, g)
		}
	}
}
