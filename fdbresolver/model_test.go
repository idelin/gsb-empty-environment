package fdbresolver

// bruteWrite is one retained committed write in the linear-scan reference
// model.
type bruteWrite struct {
	begin, end []byte
	version    uint64
}

// bruteShard keeps every live write and scans them linearly.
type bruteShard struct {
	writes      []bruteWrite
	minReadable uint64
	window      uint64
}

func newBruteShard(window uint64) *bruteShard {
	return &bruteShard{minReadable: 0, window: window}
}

func overlap(begin1, end1, begin2, end2 []byte) bool {
	// Half-open intervals overlap only when both strict orderings fail.
	return string(begin1) < string(end2) && string(begin2) < string(end1)
}

// maxVersion scans all live writes intersecting [begin, end).
func (b *bruteShard) maxVersion(begin, end []byte) uint64 {
	var max uint64
	for _, write := range b.writes {
		if overlap(begin, end, write.begin, write.end) && write.version > max {
			max = write.version
		}
	}
	return max
}

func (b *bruteShard) add(begin, end []byte, version uint64) {
	b.writes = append(b.writes, bruteWrite{
		begin:   append([]byte(nil), begin...),
		end:     append([]byte(nil), end...),
		version: version,
	})
}

func (b *bruteShard) advance(commitVersion uint64) {
	retain := uint64(0)
	if commitVersion > b.window {
		retain = commitVersion - b.window + 1
	}
	if retain > b.minReadable {
		b.minReadable = retain
	}
	kept := b.writes[:0]
	for _, write := range b.writes {
		if write.version >= retain {
			kept = append(kept, write)
		}
	}
	b.writes = kept
}

// bruteResolveBatch mirrors the production resolver semantics, including
// visibility of earlier same-batch writes through a separate scratch list.
func bruteResolveBatch(
	shards []*bruteShard,
	plans [][]int,
	batch []Transaction,
	commitVersion uint64,
) []Outcome {
	type staged struct {
		shard       int
		begin, end  []byte
		transaction int
	}
	var scratch []staged
	outcomes := make([]Outcome, len(batch))
	accepted := make([]bool, len(batch))
	for i := range batch {
		outcomes[i].Decision = Commit
		accepted[i] = true
	}

	for shard, indexes := range plans {
		model := shards[shard]
		for _, idx := range indexes {
			txn := &batch[idx]
			if txn.ReadVersion < model.minReadable {
				outcomes[idx] = Outcome{Decision: TooOld}
				accepted[idx] = false
				continue
			}
			conflict := false
			for _, rng := range txn.ReadConflictRanges {
				if model.maxVersion(rng.Begin, rng.End) > txn.ReadVersion {
					conflict = true
					break
				}
				for _, write := range scratch {
					if write.shard != shard || write.transaction == idx {
						continue
					}
					if overlap(rng.Begin, rng.End, write.begin, write.end) &&
						commitVersion > txn.ReadVersion {
						conflict = true
						break
					}
				}
				if conflict {
					break
				}
			}
			if conflict {
				outcomes[idx] = Outcome{Decision: Conflict}
				accepted[idx] = false
				continue
			}
			for _, rng := range txn.WriteConflictRanges {
				scratch = append(scratch, staged{
					shard:       shard,
					begin:       append([]byte(nil), rng.Begin...),
					end:         append([]byte(nil), rng.End...),
					transaction: idx,
				})
			}
		}
	}

	// Two-phase install: only globally accepted writes reach durable history.
	for shard, indexes := range plans {
		model := shards[shard]
		for _, idx := range indexes {
			if !accepted[idx] {
				continue
			}
			for _, rng := range batch[idx].WriteConflictRanges {
				model.add(rng.Begin, rng.End, commitVersion)
			}
		}
		model.advance(commitVersion)
	}
	for i := range outcomes {
		if accepted[i] {
			outcomes[i] = Outcome{Decision: Commit, CommitVersion: commitVersion}
		}
	}
	return outcomes
}
