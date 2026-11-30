package mvcc

// Generation 描述一个键从创建到删除之间的一代生命周期。
//
// 一次 Put 创建新的 Generation；随后的每次修改把新版本追加到 Revs 并递增
// Version；删除时墓碑版本作为该代最后一个 Rev，之后追加一个空 Generation
// 占位；键被重新创建时开启全新的 Generation，Version 重置为 1。
type Generation struct {
	// Version 该代内截至最后一个 Rev 的修改计数。
	Version int64
	// Created 该代创建版本（即第一个 Rev）。
	Created Revision
	// Revs 该代内全部修改版本，删除墓碑为最后一个元素。
	Revs []Revision
}

func (g Generation) isEmpty() bool { return len(g.Revs) == 0 }

// keyIndex 是单个键的多代版本索引，维护该键全部 Generation。
type keyIndex struct {
	key         []byte
	modified    Revision
	generations []Generation
}

func newKeyIndex(key []byte) *keyIndex {
	return &keyIndex{key: append([]byte(nil), key...)}
}

// isEmpty 在索引不存在或当前代已被墓碑终结时为 true。
func (ki *keyIndex) isEmpty() bool {
	return len(ki.generations) == 0 ||
		ki.generations[len(ki.generations)-1].isEmpty()
}

// put 追加一个修改版本；若上一代已终结则开启新一代。
func (ki *keyIndex) put(rev Revision) {
	if ki.isEmpty() {
		ki.generations = append(ki.generations, Generation{
			Version: 1,
			Created: rev,
			Revs:    []Revision{rev},
		})
	} else {
		g := &ki.generations[len(ki.generations)-1]
		g.Version++
		g.Revs = append(g.Revs, rev)
	}
	ki.modified = rev
}

// tombstone 在当前代末尾追加墓碑版本并压入空代占位。
func (ki *keyIndex) tombstone(rev Revision) error {
	if ki.isEmpty() {
		return ErrRevisionNotFound
	}
	g := &ki.generations[len(ki.generations)-1]
	g.Revs = append(g.Revs, rev)
	ki.generations = append(ki.generations, Generation{})
	ki.modified = rev
	return nil
}

// get 返回 atRev 时刻该键的状态版本：修改版本、创建版本与当时的 Version。
// 若该时刻键不存在（尚未创建或已被删除）返回 ErrRevisionNotFound。
func (ki *keyIndex) get(atRev Revision) (mod, created Revision, version int64, err error) {
	if ki.isEmpty() {
		return Revision{}, Revision{}, 0, ErrRevisionNotFound
	}
	for gi := len(ki.generations) - 1; gi >= 0; gi-- {
		g := ki.generations[gi]
		if g.isEmpty() || atRev.LessThan(g.Created) {
			continue
		}
		n := 0
		for n < len(g.Revs) && !g.Revs[n].GreaterThan(atRev) {
			n++
		}
		if n == 0 {
			continue
		}
		return g.Revs[n-1], g.Created, int64(n), nil
	}
	return Revision{}, Revision{}, 0, ErrRevisionNotFound
}

// since 返回严格大于 rev 的全部修改版本（含墓碑），按时间顺序排列。
func (ki *keyIndex) since(rev Revision) []Revision {
	var out []Revision
	for _, g := range ki.generations {
		if g.isEmpty() {
			continue
		}
		for _, r := range g.Revs {
			if r.GreaterThan(rev) {
				out = append(out, r)
			}
		}
	}
	return out
}

// compact 压缩到 atRev，返回需要从后端版本日志中删除的版本列表，
// 以及保留下来的最新有效版本。
//
// 规则：
//   - 未终结的当前代只保留 <= atRev 的最后一个有效版本，更早版本回收；
//   - 已终结（带墓碑）的代若整体落在 atRev 之前，整代（含墓碑）回收；
//   - 所有代都被回收后索引为空，调用方应从 treeIndex 中移除该键。
func (ki *keyIndex) compact(atRev Revision) (removed []Revision, keep Revision, found bool) {
	for len(ki.generations) > 0 && ki.generations[0].isEmpty() {
		ki.generations = ki.generations[1:]
	}
	for len(ki.generations) > 0 {
		g := &ki.generations[0]
		n := 0
		for n < len(g.Revs) && !g.Revs[n].GreaterThan(atRev) {
			n++
		}
		if n == 0 {
			break
		}
		keep = g.Revs[n-1]
		found = true
		// 整代都落在压缩水位之内且后面还有更新的代：该代已终结，整代过期。
		if n == len(g.Revs) && len(ki.generations) > 1 {
			removed = append(removed, g.Revs...)
			ki.generations = ki.generations[1:]
			continue
		}
		// 当前存活代：保留第 n-1 个版本，回收其之前的历史版本。
		removed = append(removed, g.Revs[:n-1]...)
		g.Revs = append([]Revision(nil), g.Revs[n-1:]...)
		break
	}
	return removed, keep, found
}
