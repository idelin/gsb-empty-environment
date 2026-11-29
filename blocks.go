package pagedattention

import (
	"bytes"
	"container/list"
	"fmt"
)

type blockState uint8

const (
	blockFree blockState = iota
	blockAllocated
	blockEvictable
)

type gpuBlock struct {
	id        BlockID
	state     blockState
	refs      int
	tokens    []TokenID
	valid     int
	hash      BlockHash
	hasHash   bool
	canonical bool
}

type cpuBlock struct {
	id     BlockID
	inUse  bool
	refs   int
	tokens []TokenID
	valid  int
}

type BlockManager struct {
	blockSize int

	gpu       []gpuBlock
	gpuFree   []BlockID
	evictLRU  *list.List
	evictElem map[BlockID]*list.Element
	prefix    map[BlockHash]BlockID

	cpu     []cpuBlock
	cpuFree []BlockID
}

type tableEntry struct {
	id    BlockID
	valid int
}

type swapEntry struct {
	cpuID BlockID
	valid int
}

type BlockTable struct {
	mgr       *BlockManager
	entries   []tableEntry
	hashes    []BlockHash
	swapped   []swapEntry
	numTokens int
}

func NewBlockManager(cfg Config) (*BlockManager, error) {
	if cfg.BlockSize <= 0 {
		return nil, fmt.Errorf("%w: block_size must be positive", ErrInvalidConfig)
	}
	if cfg.NumGPUBlocks <= 0 {
		return nil, fmt.Errorf("%w: num_gpu_blocks must be positive", ErrInvalidConfig)
	}
	if cfg.NumCPUBlocks < 0 {
		return nil, fmt.Errorf("%w: num_cpu_blocks cannot be negative", ErrInvalidConfig)
	}

	m := &BlockManager{
		blockSize: cfg.BlockSize,
		gpu:       make([]gpuBlock, cfg.NumGPUBlocks),
		gpuFree:   make([]BlockID, 0, cfg.NumGPUBlocks),
		evictLRU:  list.New(),
		evictElem: make(map[BlockID]*list.Element),
		prefix:    make(map[BlockHash]BlockID),
		cpu:       make([]cpuBlock, cfg.NumCPUBlocks),
		cpuFree:   make([]BlockID, 0, cfg.NumCPUBlocks),
	}
	for i := range m.gpu {
		id := BlockID(i)
		m.gpu[i].id = id
		m.gpu[i].state = blockFree
		m.gpuFree = append(m.gpuFree, id)
	}
	for i := range m.cpu {
		id := BlockID(i)
		m.cpu[i].id = id
		m.cpuFree = append(m.cpuFree, id)
	}
	return m, nil
}

func (m *BlockManager) BlockSize() int {
	return m.blockSize
}

func (m *BlockManager) NumGPUBlocks() int {
	return len(m.gpu)
}

func (m *BlockManager) NumCPUBlocks() int {
	return len(m.cpu)
}

func (m *BlockManager) AllocatedBlocks() int {
	return m.GPUStats().Allocated
}

func (m *BlockManager) FreeBlocks() int {
	return m.GPUStats().Free
}

func (m *BlockManager) EvictableBlocks() int {
	return m.GPUStats().Evictable
}

func (m *BlockManager) NewBlockTable() *BlockTable {
	return &BlockTable{mgr: m}
}

func (m *BlockManager) GPUStats() PoolStats {
	s := PoolStats{Total: len(m.gpu), PrefixKeys: len(m.prefix)}
	for i := range m.gpu {
		switch m.gpu[i].state {
		case blockAllocated:
			s.Allocated++
		case blockEvictable:
			s.Evictable++
		default:
			s.Free++
		}
	}
	return s
}

func (m *BlockManager) CPUStats() PoolStats {
	s := PoolStats{Total: len(m.cpu)}
	for i := range m.cpu {
		if m.cpu[i].inUse {
			s.Allocated++
		} else {
			s.Free++
		}
	}
	return s
}

func (m *BlockManager) EvictableIDs() []BlockID {
	out := make([]BlockID, 0, m.evictLRU.Len())
	for e := m.evictLRU.Front(); e != nil; e = e.Next() {
		out = append(out, e.Value.(BlockID))
	}
	return out
}

func (m *BlockManager) EnsureFree(n int) error {
	if n < 0 {
		return fmt.Errorf("%w: negative block request", ErrInvalidConfig)
	}
	for len(m.gpuFree) < n {
		if !m.evictOne() {
			s := m.GPUStats()
			return &OutOfMemoryError{
				Device:    DeviceGPU,
				Need:      n,
				Free:      s.Free,
				Evictable: s.Evictable,
				Total:     s.Total,
			}
		}
	}
	return nil
}

func (m *BlockManager) evictOne() bool {
	front := m.evictLRU.Front()
	if front == nil {
		return false
	}
	id := front.Value.(BlockID)
	b := &m.gpu[id]
	if b.state != blockEvictable || b.refs != 0 || !b.hasHash || !b.canonical {
		panic("pagedattention: corrupt evictor state")
	}
	m.evictLRU.Remove(front)
	delete(m.evictElem, id)
	if cur, ok := m.prefix[b.hash]; ok && cur == id {
		if replacement := m.findCachedDuplicate(b.hash, id); replacement != NoBlock {
			m.gpu[replacement].canonical = true
			m.prefix[b.hash] = replacement
		} else {
			delete(m.prefix, b.hash)
		}
	}
	m.resetGPUFreed(b)
	m.gpuFree = append(m.gpuFree, id)
	return true
}

func (m *BlockManager) findCachedDuplicate(hash BlockHash, exclude BlockID) BlockID {
	for i := range m.gpu {
		id := BlockID(i)
		if id == exclude {
			continue
		}
		b := &m.gpu[id]
		if b.state == blockFree || !b.hasHash || b.hash != hash || b.valid != m.blockSize {
			continue
		}
		return id
	}
	return NoBlock
}

func (m *BlockManager) resetGPUFreed(b *gpuBlock) {
	b.state = blockFree
	b.refs = 0
	b.tokens = nil
	b.valid = 0
	b.hash = BlockHash{}
	b.hasHash = false
	b.canonical = false
}

func (m *BlockManager) allocGPU() (BlockID, error) {
	if len(m.gpuFree) == 0 {
		if !m.evictOne() {
			s := m.GPUStats()
			return NoBlock, &OutOfMemoryError{
				Device:    DeviceGPU,
				Need:      1,
				Free:      s.Free,
				Evictable: s.Evictable,
				Total:     s.Total,
			}
		}
	}
	id := m.gpuFree[len(m.gpuFree)-1]
	m.gpuFree = m.gpuFree[:len(m.gpuFree)-1]
	b := &m.gpu[id]
	m.resetGPUFreed(b)
	b.state = blockAllocated
	b.refs = 1
	return id, nil
}

func (m *BlockManager) allocCPU() (BlockID, error) {
	if len(m.cpuFree) == 0 {
		s := m.CPUStats()
		return NoBlock, &OutOfMemoryError{
			Device: DeviceCPU,
			Need:   1,
			Free:   s.Free,
			Total:  s.Total,
		}
	}
	id := m.cpuFree[len(m.cpuFree)-1]
	m.cpuFree = m.cpuFree[:len(m.cpuFree)-1]
	b := &m.cpu[id]
	b.inUse = true
	b.refs = 0
	b.tokens = nil
	b.valid = 0
	return id, nil
}

func (m *BlockManager) freeCPU(id BlockID) {
	b := &m.cpu[id]
	if !b.inUse || b.refs <= 0 {
		panic("pagedattention: invalid cpu block release")
	}
	b.refs--
	if b.refs > 0 {
		return
	}
	b.inUse = false
	b.refs = 0
	b.tokens = nil
	b.valid = 0
	m.cpuFree = append(m.cpuFree, id)
}

func (m *BlockManager) acquireGPU(id BlockID) error {
	if id < 0 || int(id) >= len(m.gpu) {
		return fmt.Errorf("%w: gpu block %d", ErrInvalidBlockTable, id)
	}
	b := &m.gpu[id]
	switch b.state {
	case blockAllocated:
		b.refs++
	case blockEvictable:
		if elem := m.evictElem[id]; elem != nil {
			m.evictLRU.Remove(elem)
			delete(m.evictElem, id)
		}
		b.state = blockAllocated
		b.refs = 1
	default:
		return fmt.Errorf("%w: acquire free gpu block %d", ErrInvalidBlockTable, id)
	}
	return nil
}

func (m *BlockManager) releaseGPU(id BlockID) error {
	if id < 0 || int(id) >= len(m.gpu) {
		return fmt.Errorf("%w: gpu block %d", ErrInvalidBlockTable, id)
	}
	b := &m.gpu[id]
	if b.state != blockAllocated || b.refs <= 0 {
		return fmt.Errorf("%w: release inactive gpu block %d", ErrInvalidBlockTable, id)
	}
	b.refs--
	if b.refs > 0 {
		return nil
	}
	if b.hasHash && b.canonical {
		if cur, ok := m.prefix[b.hash]; ok && cur == id {
			b.state = blockEvictable
			m.evictElem[id] = m.evictLRU.PushBack(id)
			return nil
		}
	}
	m.resetGPUFreed(b)
	m.gpuFree = append(m.gpuFree, id)
	return nil
}

func (m *BlockManager) registerFull(b *gpuBlock, parent BlockHash) {
	b.hash = HashBlock(parent, b.tokens[:b.valid])
	b.hasHash = true
	if existing, ok := m.prefix[b.hash]; ok && existing != b.id {
		b.canonical = false
		return
	}
	b.canonical = true
	m.prefix[b.hash] = b.id
}

func (m *BlockManager) PrefixHit(tokens []TokenID) PrefixMatch {
	var parent BlockHash
	match := PrefixMatch{}
	for start := 0; start+m.blockSize <= len(tokens); start += m.blockSize {
		h := HashBlock(parent, tokens[start:start+m.blockSize])
		id, ok := m.prefix[h]
		if !ok {
			break
		}
		b := &m.gpu[id]
		if !b.hasHash || b.hash != h || b.valid != m.blockSize ||
			!bytes.Equal(tokenBytes(b.tokens[:b.valid]), tokenBytes(tokens[start:start+m.blockSize])) {
			break
		}
		match.Blocks = append(match.Blocks, id)
		match.Hashes = append(match.Hashes, h)
		match.NumTokens += m.blockSize
		parent = h
	}
	return match
}

func (m *BlockManager) AttachPrefix(t *BlockTable, tokens []TokenID) (int, error) {
	if err := m.validateTable(t); err != nil {
		return 0, err
	}
	if len(t.entries) != 0 || len(t.swapped) != 0 || t.numTokens != 0 {
		return 0, ErrNonEmptyBlockTable
	}

	var parent BlockHash
	attached := 0
	for start := 0; start+m.blockSize <= len(tokens); start += m.blockSize {
		h := HashBlock(parent, tokens[start:start+m.blockSize])
		id, ok := m.prefix[h]
		if !ok {
			break
		}
		b := &m.gpu[id]
		if !b.hasHash || b.hash != h || b.valid != m.blockSize ||
			!bytes.Equal(tokenBytes(b.tokens[:b.valid]), tokenBytes(tokens[start:start+m.blockSize])) {
			break
		}
		if err := m.acquireGPU(id); err != nil {
			return attached, err
		}
		t.entries = append(t.entries, tableEntry{id: id, valid: m.blockSize})
		t.hashes = append(t.hashes, h)
		t.numTokens += m.blockSize
		attached += m.blockSize
		parent = h
	}
	if err := m.CheckInvariant(); err != nil {
		return attached, err
	}
	return attached, nil
}

func (m *BlockManager) NeedForAppend(t *BlockTable, tokens int) int {
	if tokens <= 0 {
		return 0
	}
	haveLast := len(t.entries) != 0
	valid := 0
	refs := 0
	if haveLast {
		last := t.entries[len(t.entries)-1]
		valid = last.valid
		refs = m.gpu[last.id].refs
	}
	need := 0
	for i := 0; i < tokens; i++ {
		switch {
		case !haveLast:
			need++
			valid = 1
			refs = 1
			haveLast = true
		case valid == m.blockSize:
			need++
			valid = 1
			refs = 1
		case refs > 1:
			need++
			valid++
			refs = 1
		default:
			valid++
		}
	}
	return need
}

func (m *BlockManager) AppendTokens(t *BlockTable, tokens []TokenID) ([]CopyOp, error) {
	if err := m.validateTable(t); err != nil {
		return nil, err
	}
	if len(t.swapped) != 0 {
		return nil, ErrTableSwapped
	}
	if len(tokens) == 0 {
		return nil, nil
	}
	need := m.NeedForAppend(t, len(tokens))
	if err := m.EnsureFree(need); err != nil {
		return nil, err
	}

	copies := make([]CopyOp, 0, need)
	for _, tok := range tokens {
		if len(t.entries) == 0 || t.entries[len(t.entries)-1].valid == m.blockSize {
			id, err := m.allocGPU()
			if err != nil {
				return copies, err
			}
			t.entries = append(t.entries, tableEntry{id: id, valid: 0})
			t.hashes = append(t.hashes, BlockHash{})
		}

		lastIdx := len(t.entries) - 1
		last := &t.entries[lastIdx]
		b := &m.gpu[last.id]
		if b.refs > 1 {
			valid := last.valid
			id, err := m.allocGPU()
			if err != nil {
				return copies, err
			}
			dst := &m.gpu[id]
			dst.tokens = append(dst.tokens, b.tokens[:valid]...)
			dst.valid = valid
			srcID := last.id
			t.entries[lastIdx] = tableEntry{id: id, valid: valid}
			t.hashes[lastIdx] = BlockHash{}
			copies = append(copies, CopyOp{
				Kind:      CopyGPUToGPU,
				SrcDevice: DeviceGPU,
				DstDevice: DeviceGPU,
				Src:       srcID,
				Dst:       id,
				Tokens:    valid,
			})
			if err := m.releaseGPU(srcID); err != nil {
				return copies, err
			}
			last = &t.entries[lastIdx]
			b = &m.gpu[last.id]
		}

		b.tokens = append(b.tokens, tok)
		b.valid++
		last.valid++
		t.numTokens++
		if last.valid == m.blockSize {
			var parent BlockHash
			if lastIdx > 0 {
				parent = t.hashes[lastIdx-1]
			}
			m.registerFull(b, parent)
			t.hashes[lastIdx] = b.hash
		}
	}
	if err := m.CheckInvariant(); err != nil {
		return copies, err
	}
	return copies, nil
}

func (m *BlockManager) ForkTable(src *BlockTable) (*BlockTable, error) {
	if err := m.validateTable(src); err != nil {
		return nil, err
	}
	if len(src.swapped) != 0 {
		return nil, ErrTableSwapped
	}
	dst := &BlockTable{mgr: m}
	dst.entries = append(dst.entries, src.entries...)
	dst.hashes = append(dst.hashes, src.hashes...)
	dst.numTokens = src.numTokens
	for i, ent := range dst.entries {
		if err := m.acquireGPU(ent.id); err != nil {
			for j := 0; j < i; j++ {
				_ = m.releaseGPU(dst.entries[j].id)
			}
			return nil, err
		}
	}
	if err := m.CheckInvariant(); err != nil {
		return nil, err
	}
	return dst, nil
}

func (m *BlockManager) ReleaseTable(t *BlockTable) error {
	if err := m.validateTable(t); err != nil {
		return err
	}
	for _, ent := range t.entries {
		if err := m.releaseGPU(ent.id); err != nil {
			return err
		}
	}
	for _, ent := range t.swapped {
		m.freeCPU(ent.cpuID)
	}
	t.entries = nil
	t.hashes = nil
	t.swapped = nil
	t.numTokens = 0
	return m.CheckInvariant()
}

func (m *BlockManager) SwapOut(t *BlockTable) ([]CopyOp, error) {
	return m.SwapOutGroup([]*BlockTable{t})
}

func (m *BlockManager) SwapIn(t *BlockTable) ([]CopyOp, error) {
	return m.SwapInGroup([]*BlockTable{t})
}

// SwapOutGroup swaps a set of block tables atomically. Blocks shared by
// multiple tables are copied once and retain a CPU-side reference count.
func (m *BlockManager) SwapOutGroup(tables []*BlockTable) ([]CopyOp, error) {
	unique := make([]BlockID, 0)
	seen := make(map[BlockID]bool)
	seenTables := make(map[*BlockTable]bool, len(tables))
	for _, table := range tables {
		if err := m.validateTable(table); err != nil {
			return nil, err
		}
		if seenTables[table] {
			return nil, fmt.Errorf("%w: duplicate table in swap group", ErrInvalidBlockTable)
		}
		seenTables[table] = true
		if len(table.swapped) != 0 {
			return nil, ErrTableSwapped
		}
		for _, ent := range table.entries {
			if !seen[ent.id] {
				seen[ent.id] = true
				unique = append(unique, ent.id)
			}
		}
	}
	if len(unique) > len(m.cpuFree) {
		return nil, &OutOfMemoryError{
			Device: DeviceCPU,
			Need:   len(unique),
			Free:   len(m.cpuFree),
			Total:  len(m.cpu),
		}
	}

	cpuFor := make(map[BlockID]BlockID, len(unique))
	ops := make([]CopyOp, 0, len(unique))
	for _, gpuID := range unique {
		cpuID, err := m.allocCPU()
		if err != nil {
			for _, id := range cpuFor {
				m.cpu[id].refs = 1
				m.freeCPU(id)
			}
			return nil, err
		}
		b := &m.gpu[gpuID]
		cpu := &m.cpu[cpuID]
		cpu.tokens = append(cpu.tokens, b.tokens[:b.valid]...)
		cpu.valid = b.valid
		cpuFor[gpuID] = cpuID
		ops = append(ops, CopyOp{
			Kind:      CopyGPUToCPU,
			SrcDevice: DeviceGPU,
			DstDevice: DeviceCPU,
			Src:       gpuID,
			Dst:       cpuID,
			Tokens:    b.valid,
		})
	}

	swappedByTable := make([][]swapEntry, len(tables))
	for i, table := range tables {
		entries := make([]swapEntry, 0, len(table.entries))
		for _, ent := range table.entries {
			cpuID := cpuFor[ent.id]
			m.cpu[cpuID].refs++
			entries = append(entries, swapEntry{cpuID: cpuID, valid: ent.valid})
		}
		swappedByTable[i] = entries
	}
	for _, table := range tables {
		for _, ent := range table.entries {
			if err := m.releaseGPU(ent.id); err != nil {
				return nil, err
			}
		}
	}
	for i, table := range tables {
		table.entries = nil
		table.hashes = nil
		table.swapped = swappedByTable[i]
	}
	if err := m.CheckInvariant(); err != nil {
		return nil, err
	}
	return ops, nil
}

func (m *BlockManager) SwapInGroup(tables []*BlockTable) ([]CopyOp, error) {
	unique := make([]BlockID, 0)
	seen := make(map[BlockID]bool)
	seenTables := make(map[*BlockTable]bool, len(tables))
	for _, table := range tables {
		if err := m.validateTable(table); err != nil {
			return nil, err
		}
		if seenTables[table] {
			return nil, fmt.Errorf("%w: duplicate table in swap group", ErrInvalidBlockTable)
		}
		seenTables[table] = true
		if len(table.swapped) == 0 && len(table.entries) != 0 {
			return nil, ErrTableNotSwapped
		}
		for _, sw := range table.swapped {
			if !seen[sw.cpuID] {
				seen[sw.cpuID] = true
				unique = append(unique, sw.cpuID)
			}
		}
	}
	if len(unique) == 0 {
		return nil, nil
	}
	if len(unique) > len(m.gpu) {
		return nil, fmt.Errorf("%w: swap-in needs %d unique blocks, pool has %d",
			ErrGroupTooLarge, len(unique), len(m.gpu))
	}
	if err := m.EnsureFree(len(unique)); err != nil {
		return nil, err
	}

	gpuFor := make(map[BlockID]BlockID, len(unique))
	ops := make([]CopyOp, 0, len(unique))
	for _, cpuID := range unique {
		gpuID, err := m.allocGPU()
		if err != nil {
			for _, id := range gpuFor {
				_ = m.releaseGPU(id)
			}
			return nil, err
		}
		cpu := &m.cpu[cpuID]
		b := &m.gpu[gpuID]
		b.tokens = append(b.tokens, cpu.tokens[:cpu.valid]...)
		b.valid = cpu.valid
		b.refs = 0
		gpuFor[cpuID] = gpuID
		ops = append(ops, CopyOp{
			Kind:      CopyCPUToGPU,
			SrcDevice: DeviceCPU,
			DstDevice: DeviceGPU,
			Src:       cpuID,
			Dst:       gpuID,
			Tokens:    cpu.valid,
		})
	}

	newEntries := make([][]tableEntry, len(tables))
	newHashes := make([][]BlockHash, len(tables))
	newTokens := make([]int, len(tables))
	for i, table := range tables {
		entries := make([]tableEntry, 0, len(table.swapped))
		hashes := make([]BlockHash, 0, len(table.swapped))
		total := 0
		for j, sw := range table.swapped {
			gpuID := gpuFor[sw.cpuID]
			b := &m.gpu[gpuID]
			b.refs++
			entries = append(entries, tableEntry{id: gpuID, valid: sw.valid})
			hashes = append(hashes, BlockHash{})
			total += sw.valid
			if sw.valid == m.blockSize {
				var parent BlockHash
				if j > 0 {
					parent = hashes[j-1]
				}
				hash := HashBlock(parent, b.tokens[:sw.valid])
				if b.hasHash && b.hash != hash {
					for _, id := range gpuFor {
						_ = m.releaseGPU(id)
					}
					return nil, fmt.Errorf("%w: shared swap block has inconsistent parents", ErrInvalidBlockTable)
				}
				if !b.hasHash {
					b.hash = hash
					b.hasHash = true
					m.registerFull(b, parent)
				}
				hashes[j] = hash
			}
		}
		newEntries[i] = entries
		newHashes[i] = hashes
		newTokens[i] = total
	}

	for _, table := range tables {
		for _, sw := range table.swapped {
			m.freeCPU(sw.cpuID)
		}
	}
	for i, table := range tables {
		table.entries = newEntries[i]
		table.hashes = newHashes[i]
		table.swapped = nil
		table.numTokens = newTokens[i]
	}
	if err := m.CheckInvariant(); err != nil {
		return nil, err
	}
	return ops, nil
}

func (m *BlockManager) validateTable(t *BlockTable) error {
	if t == nil || t.mgr != m {
		return fmt.Errorf("%w: block table belongs to another manager", ErrInvalidBlockTable)
	}
	return nil
}

func (t *BlockTable) NumBlocks() int {
	return len(t.entries) + len(t.swapped)
}

func (t *BlockTable) GPUNumBlocks() int {
	return len(t.entries)
}

func (t *BlockTable) SwappedNumBlocks() int {
	return len(t.swapped)
}

func (t *BlockTable) NumTokens() int {
	return t.numTokens
}

func (t *BlockTable) IsSwapped() bool {
	return len(t.swapped) != 0
}

func (t *BlockTable) BlockIDs() []BlockID {
	out := make([]BlockID, len(t.entries))
	for i, ent := range t.entries {
		out[i] = ent.id
	}
	return out
}

func (t *BlockTable) BlockLengths() []int {
	out := make([]int, len(t.entries))
	for i, ent := range t.entries {
		out[i] = ent.valid
	}
	return out
}

func (t *BlockTable) Hashes() []BlockHash {
	return append([]BlockHash(nil), t.hashes...)
}

func (t *BlockTable) KVTokens() []TokenID {
	if t.mgr == nil {
		return nil
	}
	out := make([]TokenID, 0, t.numTokens)
	if len(t.swapped) != 0 {
		for _, sw := range t.swapped {
			out = append(out, t.mgr.cpu[sw.cpuID].tokens[:sw.valid]...)
		}
		return out
	}
	for _, ent := range t.entries {
		out = append(out, t.mgr.gpu[ent.id].tokens[:ent.valid]...)
	}
	return out
}

func (m *BlockManager) CheckInvariant() error {
	gpu := m.GPUStats()
	if err := gpu.Check(); err != nil {
		return err
	}
	for i := range m.gpu {
		b := &m.gpu[i]
		switch b.state {
		case blockAllocated:
			if b.refs <= 0 {
				return fmt.Errorf("%w: allocated gpu block %d has refs=%d", ErrInvalidBlockTable, i, b.refs)
			}
		case blockEvictable:
			if b.refs != 0 || !b.hasHash || !b.canonical {
				return fmt.Errorf("%w: invalid evictable gpu block %d", ErrInvalidBlockTable, i)
			}
		case blockFree:
			if b.refs != 0 || b.hasHash || b.canonical || len(b.tokens) != 0 || b.valid != 0 {
				return fmt.Errorf("%w: dirty free gpu block %d", ErrInvalidBlockTable, i)
			}
		default:
			return fmt.Errorf("%w: unknown gpu block state %d", ErrInvalidBlockTable, b.state)
		}
	}
	evictable := 0
	seenLRU := make(map[BlockID]bool, m.evictLRU.Len())
	for e := m.evictLRU.Front(); e != nil; e = e.Next() {
		id := e.Value.(BlockID)
		if seenLRU[id] {
			return fmt.Errorf("%w: duplicate lru block %d", ErrInvalidBlockTable, id)
		}
		seenLRU[id] = true
		if m.evictElem[id] != e {
			return fmt.Errorf("%w: lru index mismatch for block %d", ErrInvalidBlockTable, id)
		}
		b := &m.gpu[id]
		if b.state != blockEvictable || b.refs != 0 || !b.hasHash || !b.canonical {
			return fmt.Errorf("%w: invalid evictable block %d", ErrInvalidBlockTable, id)
		}
		evictable++
	}
	if evictable != gpu.Evictable {
		return fmt.Errorf("%w: lru has %d evictable, stats says %d", ErrInvalidBlockTable, evictable, gpu.Evictable)
	}
	for h, id := range m.prefix {
		if id < 0 || int(id) >= len(m.gpu) {
			return fmt.Errorf("%w: prefix key points to block %d", ErrInvalidBlockTable, id)
		}
		b := &m.gpu[id]
		if !b.hasHash || b.hash != h || !b.canonical || b.valid != m.blockSize {
			return fmt.Errorf("%w: prefix entry for block %d is stale", ErrInvalidBlockTable, id)
		}
		if b.state == blockEvictable && !seenLRU[id] {
			return fmt.Errorf("%w: evictable prefix block %d missing from lru", ErrInvalidBlockTable, id)
		}
	}
	cpu := m.CPUStats()
	if cpu.Allocated+cpu.Free != cpu.Total {
		return fmt.Errorf("%w: cpu accounting mismatch", ErrInvalidBlockTable)
	}
	for i := range m.cpu {
		b := &m.cpu[i]
		if b.inUse && b.refs <= 0 {
			return fmt.Errorf("%w: in-use cpu block %d has refs=%d", ErrInvalidBlockTable, i, b.refs)
		}
		if !b.inUse && b.refs != 0 {
			return fmt.Errorf("%w: free cpu block %d has refs=%d", ErrInvalidBlockTable, i, b.refs)
		}
	}
	return nil
}

func tokenBytes(tokens []TokenID) []byte {
	out := make([]byte, 0, len(tokens)*4)
	for _, tok := range tokens {
		v := uint32(tok)
		out = append(out, byte(v), byte(v>>8), byte(v>>16), byte(v>>24))
	}
	return out
}
