package specdecode

import (
	"errors"
	"fmt"
)

// Block is a physical KV block spanning BlockSize consecutive cache slots.
// refs counts occupied slots backed by the block; the block returns to the pool
// once refs reaches zero.
type Block struct {
	ID   int
	refs int
}

// Refs returns the current number of slot references held by the block.
func (b *Block) Refs() int { return b.refs }

// BlockPool is a fixed-size pool of equally sized physical KV blocks.
type BlockPool struct {
	blockSize int
	blocks    []*Block
	free      []*Block
}

// NewBlockPool creates numBlocks blocks, each spanning blockSize cache slots.
func NewBlockPool(numBlocks, blockSize int) (*BlockPool, error) {
	if numBlocks <= 0 {
		return nil, fmt.Errorf("specdecode: numBlocks must be positive, got %d", numBlocks)
	}
	if blockSize <= 0 {
		return nil, fmt.Errorf("specdecode: blockSize must be positive, got %d", blockSize)
	}
	blocks := make([]*Block, numBlocks)
	free := make([]*Block, 0, numBlocks)
	for i := range blocks {
		b := &Block{ID: i}
		blocks[i] = b
		free = append(free, b)
	}
	return &BlockPool{blockSize: blockSize, blocks: blocks, free: free}, nil
}

// TotalBlocks reports the pool capacity in blocks.
func (p *BlockPool) TotalBlocks() int { return len(p.blocks) }

// FreeBlocks reports how many blocks currently have no references.
func (p *BlockPool) FreeBlocks() int { return len(p.free) }

// BlockSize returns the number of cache slots per block.
func (p *BlockPool) BlockSize() int { return p.blockSize }

func (p *BlockPool) retain(b *Block) {
	if b.refs == 0 {
		for i := len(p.free) - 1; i >= 0; i-- {
			if p.free[i] == b {
				p.free = append(p.free[:i], p.free[i+1:]...)
				break
			}
		}
	}
	b.refs++
}

func (p *BlockPool) release(b *Block) {
	if b == nil || b.refs == 0 {
		return
	}
	b.refs--
	if b.refs == 0 {
		p.free = append(p.free, b)
	}
}

func (p *BlockPool) acquire() (*Block, error) {
	if len(p.free) == 0 {
		return nil, errors.New("specdecode: KV block pool exhausted")
	}
	b := p.free[len(p.free)-1]
	p.free = p.free[:len(p.free)-1]
	return b, nil
}

type kvSlot struct {
	key   []float64
	value []float64
	node  int    // flattened draft node occupying the slot, -1 when free
	block *Block // physical block backing an occupied slot; nil when free
}

// KVCache is a slot-based paged KV cache backed by a BlockPool. Slots hold the
// temporary per-node K/V states produced by one flattened tree forward pass.
type KVCache struct {
	slots   []kvSlot
	scratch kvSlot
	pool    *BlockPool
	dim     int
}

// NewKVCache creates numSlots cache slots, each storing key/value vectors of
// dimension dim. Physical blocks are assigned to occupied slots on demand.
func NewKVCache(pool *BlockPool, numSlots, dim int) (*KVCache, error) {
	if pool == nil {
		return nil, errors.New("specdecode: NewKVCache requires a non-nil BlockPool")
	}
	if numSlots <= 0 {
		return nil, fmt.Errorf("specdecode: numSlots must be positive, got %d", numSlots)
	}
	if dim <= 0 {
		return nil, fmt.Errorf("specdecode: dim must be positive, got %d", dim)
	}
	slots := make([]kvSlot, numSlots)
	for i := range slots {
		slots[i].node = -1
	}
	return &KVCache{
		slots:   slots,
		pool:    pool,
		dim:     dim,
		scratch: kvSlot{node: -1},
	}, nil
}

// Capacity returns the number of cache slots.
func (c *KVCache) Capacity() int { return len(c.slots) }

// Dim returns the key/value vector dimension.
func (c *KVCache) Dim() int { return c.dim }

// ScratchIndex is the sentinel slot index identifying the internal scratch
// register used to break cyclic overlapping moves.
func (c *KVCache) ScratchIndex() int { return len(c.slots) }

// FreeSlots reports how many slots currently hold no node.
func (c *KVCache) FreeSlots() int {
	free := 0
	for i := range c.slots {
		if c.slots[i].node == -1 {
			free++
		}
	}
	return free
}

// SlotNode returns the flattened draft node occupying slot s, or -1 if free.
func (c *KVCache) SlotNode(s int) int {
	if s < 0 || s >= len(c.slots) {
		return -1
	}
	return c.slots[s].node
}

// SlotKey returns a copy of the key vector stored in slot s.
func (c *KVCache) SlotKey(s int) []float64 {
	if s < 0 || s >= len(c.slots) || c.slots[s].key == nil {
		return nil
	}
	return append([]float64(nil), c.slots[s].key...)
}

// SlotValue returns a copy of the value vector stored in slot s.
func (c *KVCache) SlotValue(s int) []float64 {
	if s < 0 || s >= len(c.slots) || c.slots[s].value == nil {
		return nil
	}
	return append([]float64(nil), c.slots[s].value...)
}

// BlockRefs returns the current reference count of the physical block backing
// slot s.
func (c *KVCache) BlockRefs(s int) int {
	if s < 0 || s >= len(c.slots) {
		return -1
	}
	if c.slots[s].block == nil {
		return 0
	}
	return c.slots[s].block.refs
}

// WriteTree stores the K/V vectors of a flattened K-node tree forward pass into
// the given slots. slotAssign[j] is the cache slot holding flattened node j;
// keys[j] and values[j] are its vectors. Slots must be distinct and free.
func (c *KVCache) WriteTree(slotAssign []int, keys, values [][]float64) error {
	k := len(slotAssign)
	if len(keys) != k || len(values) != k {
		return fmt.Errorf("specdecode: WriteTree length mismatch: %d slots, %d keys, %d values", k, len(keys), len(values))
	}
	seen := make(map[int]bool, k)
	for j, s := range slotAssign {
		if s < 0 || s >= len(c.slots) {
			return fmt.Errorf("specdecode: node %d assigned to slot %d outside [0,%d)", j, s, len(c.slots))
		}
		if seen[s] {
			return fmt.Errorf("specdecode: slot %d assigned to multiple nodes", s)
		}
		seen[s] = true
		if c.slots[s].node != -1 {
			return fmt.Errorf("specdecode: slot %d already occupied by node %d", s, c.slots[s].node)
		}
		if len(keys[j]) != c.dim || len(values[j]) != c.dim {
			return fmt.Errorf("specdecode: node %d vectors have dim %d/%d, cache dim is %d", j, len(keys[j]), len(values[j]), c.dim)
		}
	}

	for j, s := range slotAssign {
		slot := &c.slots[s]
		if slot.block == nil {
			// Assign a physical block to a whole blockSize-aligned slot group
			// on first touch; neighboring slots share the same physical block.
			groupRoot := (s / c.pool.blockSize) * c.pool.blockSize
			b, err := c.pool.acquire()
			if err != nil {
				return fmt.Errorf("specdecode: cannot back slot %d: %w", s, err)
			}
			for g := groupRoot; g < groupRoot+c.pool.blockSize && g < len(c.slots); g++ {
				if c.slots[g].block == nil {
					c.slots[g].block = b
				}
			}
		}
		c.pool.retain(slot.block)
		slot.key = append([]float64(nil), keys[j]...)
		slot.value = append([]float64(nil), values[j]...)
		slot.node = j
	}
	return nil
}

func cloneVec(v []float64) []float64 {
	if v == nil {
		return nil
	}
	return append([]float64(nil), v...)
}

// OpKind enumerates the ordered operations of a compaction plan.
type OpKind int

const (
	// OpMove copies K/V and the node tag from Src to Dst and frees Src.
	OpMove OpKind = iota
	// OpScratchLoad copies Src into the internal scratch register (source kept).
	OpScratchLoad
	// OpScratchStore copies the scratch register into Dst, freeing the original
	// source and clearing the scratch register.
	OpScratchStore
	// OpClear invalidates and zeroes a rejected-branch slot.
	OpClear
)

// Op is one ordered cache operation.
type Op struct {
	Kind OpKind
	Src  int
	Dst  int
	// ScratchSource is the original source slot that an OpScratchStore frees.
	// It is -1 for every other op kind.
	ScratchSource int
}

// Move requests a copy of cache slot Src into slot Dst.
type Move struct {
	Src int
	Dst int
}

// Plan is an overlap-safe, ordered sequence of cache operations.
type Plan struct {
	// Moves are the originally requested non-trivial moves.
	Moves []Move
	// Ops is the execution order that never overwrites a slot before every
	// move still needing its data has read it.
	Ops []Op
	// ClearSlots are slots that hold rejected branches and must be reclaimed.
	ClearSlots []int
	// ScratchIndex identifies the scratch register (KVCache.ScratchIndex).
	ScratchIndex int
}

// BuildCompactionPlan turns an arbitrary set of overlapping moves into a safe
// operation schedule. numSlots is the cache capacity; the internal scratch
// register uses sentinel index numSlots. clearSlots lists additional slots to
// invalidate (they must not be move destinations).
func BuildCompactionPlan(moves []Move, clearSlots []int, numSlots int) (*Plan, error) {
	if numSlots <= 0 {
		return nil, fmt.Errorf("specdecode: numSlots must be positive, got %d", numSlots)
	}

	effective := make([]Move, 0, len(moves))
	writer := make(map[int]int) // destination slot -> move index in effective
	for mi, m := range moves {
		if m.Src < 0 || m.Src >= numSlots {
			return nil, fmt.Errorf("specdecode: move %d source %d outside [0,%d)", mi, m.Src, numSlots)
		}
		if m.Dst < 0 || m.Dst >= numSlots {
			return nil, fmt.Errorf("specdecode: move %d destination %d outside [0,%d)", mi, m.Dst, numSlots)
		}
		if m.Src == m.Dst {
			continue
		}
		if _, dup := writer[m.Dst]; dup {
			return nil, fmt.Errorf("specdecode: slot %d is the destination of multiple moves", m.Dst)
		}
		writer[m.Dst] = len(effective)
		effective = append(effective, m)
	}

	clearSet := make(map[int]bool)
	for _, s := range clearSlots {
		if s < 0 || s >= numSlots {
			return nil, fmt.Errorf("specdecode: clear slot %d outside [0,%d)", s, numSlots)
		}
		if _, isDst := writer[s]; isDst {
			return nil, fmt.Errorf("specdecode: clear slot %d is also a move destination", s)
		}
		if clearSet[s] {
			return nil, fmt.Errorf("specdecode: clear slot %d listed more than once", s)
		}
		clearSet[s] = true
	}

	// Edge a -> b means move a writes a slot that move b still has to read, so
	// a must execute before b.
	indeg := make([]int, len(effective))
	adj := make([][]int, len(effective))
	for mi, m := range effective {
		if reader, ok := writer[m.Src]; ok && reader != mi {
			adj[mi] = append(adj[mi], reader)
			indeg[reader]++
		}
	}

	queue := make([]int, 0, len(effective))
	for mi, d := range indeg {
		if d == 0 {
			queue = append(queue, mi)
		}
	}
	ops := make([]Op, 0, len(effective)+len(clearSlots)+2)
	done := make([]bool, len(effective))
	for head := 0; head < len(queue); head++ {
		mi := queue[head]
		done[mi] = true
		ops = append(ops, Op{Kind: OpMove, Src: effective[mi].Src, Dst: effective[mi].Dst})
		for _, next := range adj[mi] {
			indeg[next]--
			if indeg[next] == 0 {
				queue = append(queue, next)
			}
		}
	}

	// Every remaining component is a disjoint simple cycle (each slot has at
	// most one reader and one writer). Break each cycle with the scratch
	// register: save one source into scratch, then walk the chain forward so
	// every move reads its source slot before the next move overwrites it, and
	// finally store the saved scratch value into the first destination.
	processed := make([]bool, len(effective))
	for mi := range effective {
		if done[mi] || processed[mi] {
			continue
		}
		cycle := make([]int, 0)
		cur := mi
		for {
			processed[cur] = true
			cycle = append(cycle, cur)
			// Follow the move that writes into this move's source slot: that is
			// the predecessor whose data must be relocated before cur overwrites.
			next, ok := writer[effective[cur].Src]
			if !ok {
				return nil, errors.New("specdecode: internal error: residual compaction component is not a cycle")
			}
			if next == mi {
				break
			}
			cur = next
		}

		first := effective[cycle[0]]
		ops = append(ops, Op{Kind: OpScratchLoad, Src: first.Src, Dst: numSlots})
		// Walk forward: cycle[1] writes into first.Src (now freed by scratch),
		// cycle[2] writes into cycle[1].Src, and so on, so each source still
		// holds its original payload when it is read.
		for idx := 1; idx < len(cycle); idx++ {
			m := effective[cycle[idx]]
			ops = append(ops, Op{Kind: OpMove, Src: m.Src, Dst: m.Dst})
		}
		ops = append(ops, Op{Kind: OpScratchStore, Src: numSlots, Dst: first.Dst, ScratchSource: first.Src})
	}

	for _, s := range clearSlots {
		ops = append(ops, Op{Kind: OpClear, Src: s, Dst: -1})
	}

	return &Plan{
		Moves:        append([]Move(nil), effective...),
		Ops:          ops,
		ClearSlots:   append([]int(nil), clearSlots...),
		ScratchIndex: numSlots,
	}, nil
}

// BuildTreeCompactionPlan schedules the accepted-path compaction for one tree
// round. acceptedFlat are the flattened accepted nodes in path order;
// destinations are their target slots (typically prefixLen, prefixLen+1, ...);
// treeSlots[j] is the temporary slot holding flattened node j. All other tree
// slots are scheduled for reclamation as rejected branches.
func (c *KVCache) BuildTreeCompactionPlan(acceptedFlat, destinations, treeSlots []int) (*Plan, error) {
	if len(acceptedFlat) != len(destinations) {
		return nil, fmt.Errorf("specdecode: %d accepted nodes but %d destinations", len(acceptedFlat), len(destinations))
	}
	if len(treeSlots) == 0 {
		return nil, errors.New("specdecode: empty treeSlots")
	}

	acceptedSet := make(map[int]bool, len(acceptedFlat))
	moves := make([]Move, 0, len(acceptedFlat))
	for i, node := range acceptedFlat {
		if node < 0 || node >= len(treeSlots) {
			return nil, fmt.Errorf("specdecode: accepted node %d outside tree slots", node)
		}
		if acceptedSet[node] {
			return nil, fmt.Errorf("specdecode: accepted node %d listed twice", node)
		}
		acceptedSet[node] = true
		src := treeSlots[node]
		dst := destinations[i]
		if src < 0 || src >= len(c.slots) {
			return nil, fmt.Errorf("specdecode: node %d source slot %d out of range", node, src)
		}
		if dst < 0 || dst >= len(c.slots) {
			return nil, fmt.Errorf("specdecode: destination slot %d out of range", dst)
		}
		if src != dst {
			moves = append(moves, Move{Src: src, Dst: dst})
		}
	}

	destSet := make(map[int]bool, len(destinations))
	for _, dst := range destinations {
		destSet[dst] = true
	}
	clearSlots := make([]int, 0)
	seenTreeSlot := make(map[int]bool)
	for node, s := range treeSlots {
		if s < 0 || s >= len(c.slots) {
			return nil, fmt.Errorf("specdecode: tree slot for node %d is %d, out of range", node, s)
		}
		if seenTreeSlot[s] {
			return nil, fmt.Errorf("specdecode: tree slot %d backs multiple nodes", s)
		}
		seenTreeSlot[s] = true
		if acceptedSet[node] {
			continue
		}
		// A rejected node may sit in a slot that an accepted node is moving
		// into; such slots are reclaimed by the move itself and must not also be
		// scheduled for an OpClear.
		if !destSet[s] {
			clearSlots = append(clearSlots, s)
		}
	}

	return BuildCompactionPlan(moves, clearSlots, len(c.slots))
}

// ApplyPlan executes an overlap-safe compaction plan: accepted-path K/V states
// are compacted to their destinations, every rejected-branch slot is cleared,
// and physical block references are released immediately as slots are
// relinquished. Rejected data never survives into the compacted prefix.
func (c *KVCache) ApplyPlan(plan *Plan) error {
	if plan == nil {
		return errors.New("specdecode: ApplyPlan received nil plan")
	}
	if plan.ScratchIndex != len(c.slots) {
		return fmt.Errorf("specdecode: plan scratch index %d does not match cache scratch %d", plan.ScratchIndex, len(c.slots))
	}

	for _, op := range plan.Ops {
		switch op.Kind {
		case OpMove:
			if err := c.applyMove(op.Src, op.Dst); err != nil {
				return err
			}
		case OpScratchLoad:
			if op.Src < 0 || op.Src >= len(c.slots) {
				return fmt.Errorf("specdecode: scratch load from invalid slot %d", op.Src)
			}
			src := &c.slots[op.Src]
			if src.node == -1 {
				return fmt.Errorf("specdecode: scratch load from empty slot %d", op.Src)
			}
			c.scratch.key = cloneVec(src.key)
			c.scratch.value = cloneVec(src.value)
			c.scratch.node = src.node
			c.scratch.block = src.block
			// The scratch register owns an independent reference so that later
			// cycle moves overwriting the source slot cannot release the block
			// while the saved payload still needs it.
			c.pool.retain(src.block)
		case OpScratchStore:
			if op.Dst < 0 || op.Dst >= len(c.slots) {
				return fmt.Errorf("specdecode: scratch store to invalid slot %d", op.Dst)
			}
			if c.scratch.node == -1 {
				return errors.New("specdecode: scratch register empty during scratch store")
			}
			srcBlock := c.scratch.block
			srcKey, srcValue := c.scratch.key, c.scratch.value
			srcNode := c.scratch.node
			srcSlot := op.ScratchSource
			if srcSlot < 0 || srcSlot >= len(c.slots) {
				return fmt.Errorf("specdecode: scratch store references invalid source slot %d", srcSlot)
			}
			// The original source slot may already hold another cycle node by
			// the time the scratch is stored, so it must not be touched here.
			// The scratch register still owns one reference to the source block.
			if err := c.storeTo(op.Dst, srcKey, srcValue, srcNode, srcBlock); err != nil {
				return err
			}
			c.pool.release(srcBlock)
			c.scratch.key = nil
			c.scratch.value = nil
			c.scratch.node = -1
			c.scratch.block = nil
		case OpClear:
			if op.Src < 0 || op.Src >= len(c.slots) {
				return fmt.Errorf("specdecode: clear op references invalid slot %d", op.Src)
			}
			if c.slots[op.Src].node == -1 {
				return fmt.Errorf("specdecode: clear op on already empty slot %d", op.Src)
			}
			c.pool.release(c.slots[op.Src].block)
			c.clearSlotData(op.Src)
		default:
			return fmt.Errorf("specdecode: unknown op kind %d", op.Kind)
		}
	}
	return nil
}

// applyMove relocates an occupied source slot into the destination slot,
// updating both physical block references.
func (c *KVCache) applyMove(src, dst int) error {
	if src < 0 || src >= len(c.slots) || dst < 0 || dst >= len(c.slots) {
		return fmt.Errorf("specdecode: move op references invalid slots %d -> %d", src, dst)
	}
	s := &c.slots[src]
	if s.node == -1 {
		return fmt.Errorf("specdecode: move from empty slot %d", src)
	}
	srcBlock := s.block
	if err := c.storeTo(dst, s.key, s.value, s.node, srcBlock); err != nil {
		return err
	}
	c.pool.release(srcBlock)
	c.clearSlotData(src)
	return nil
}

// storeTo writes payload into dst, assigning or reusing a physical block. Any
// block previously backing an occupied destination slot is released first.
// The caller owns the source reference and releases it separately after the
// read.
func (c *KVCache) storeTo(dst int, key, value []float64, node int, srcBlock *Block) error {
	d := &c.slots[dst]
	if d.node != -1 {
		c.pool.release(d.block)
	}
	if d.block == nil {
		if err := c.ensureGroupBlock(dst); err != nil {
			return err
		}
	}
	c.pool.retain(d.block)
	d.key = cloneVec(key)
	d.value = cloneVec(value)
	d.node = node
	_ = srcBlock
	return nil
}

// ensureGroupBlock acquires a physical block for the blockSize-aligned group
// containing slot s and wires every still-unwired slot of the group to it.
func (c *KVCache) ensureGroupBlock(s int) error {
	groupRoot := (s / c.pool.blockSize) * c.pool.blockSize
	b, err := c.pool.acquire()
	if err != nil {
		return fmt.Errorf("specdecode: cannot back slot %d: %w", s, err)
	}
	for g := groupRoot; g < groupRoot+c.pool.blockSize && g < len(c.slots); g++ {
		if c.slots[g].block == nil {
			c.slots[g].block = b
		}
	}
	return nil
}

func (c *KVCache) clearSlotData(s int) {
	slot := &c.slots[s]
	slot.key = nil
	slot.value = nil
	slot.node = -1
	// Group slots share a physical block; only detach when the block has been
	// fully released, otherwise sibling slots keep the valid pointer.
	if slot.block != nil && slot.block.refs == 0 {
		slot.block = nil
	}
}
