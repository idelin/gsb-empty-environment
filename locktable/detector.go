package locktable

// edgeMsg adds or refreshes a wait-for edge waiter -> holder.
type edgeMsg struct {
	waiter string
	holder string
}

// detector maintains the distributed wait-for graph and runs a single
// background goroutine that performs asynchronous cycle detection. The
// graph itself is owned exclusively by that goroutine, so detection is
// race-free; lock-table workers communicate through bounded channels.
type detector struct {
	lt *LockTable

	edges    chan edgeMsg
	dropNode chan string
	dropWait chan string
	stop     chan struct{}
	done     chan struct{}

	// graph is touched only by the run goroutine.
	graph map[string]map[string]struct{}
}

func newDetector(lt *LockTable) *detector {
	d := &detector{
		lt:       lt,
		edges:    make(chan edgeMsg, 4096),
		dropNode: make(chan string, 4096),
		dropWait: make(chan string, 4096),
		stop:     make(chan struct{}),
		done:     make(chan struct{}),
		graph:    make(map[string]map[string]struct{}),
	}
	go d.run()
	return d
}

func (d *detector) close() {
	close(d.stop)
	<-d.done
}

// addEdge records an asynchronous probe: waiter is blocked on holder.
func (d *detector) addEdge(waiter, holder string) {
	select {
	case d.edges <- edgeMsg{waiter: waiter, holder: holder}:
	case <-d.stop:
	}
}

// removeNode purges a committed/aborted transaction from the graph.
func (d *detector) removeNode(id string) {
	select {
	case d.dropNode <- id:
	case <-d.stop:
	}
}

// removeWaiter purges every outgoing edge of a waiter that gave up.
func (d *detector) removeWaiter(id string) {
	select {
	case d.dropWait <- id:
	case <-d.stop:
	}
}

func (d *detector) run() {
	defer close(d.done)
	for {
		select {
		case <-d.stop:
			return
		case msg := <-d.edges:
			d.applyEdge(msg)
			d.drainAndDetect()
		case id := <-d.dropNode:
			d.deleteNode(id)
			d.drainAndDetect()
		case id := <-d.dropWait:
			delete(d.graph, id)
			d.drainAndDetect()
		}
	}
}

// drainAndDetect flushes every pending graph mutation, then scans for
// cycles and breaks them deterministically.
func (d *detector) drainAndDetect() {
	for {
		select {
		case msg := <-d.edges:
			d.applyEdge(msg)
			continue
		case id := <-d.dropNode:
			d.deleteNode(id)
			continue
		case id := <-d.dropWait:
			delete(d.graph, id)
			continue
		default:
		}
		break
	}
	for {
		cycle := d.findCycle()
		if cycle == nil {
			return
		}
		victim := d.pickVictim(cycle)
		d.breakCycle(victim)
	}
}

func (d *detector) applyEdge(msg edgeMsg) {
	if msg.waiter == msg.holder {
		return
	}
	out, ok := d.graph[msg.waiter]
	if !ok {
		out = map[string]struct{}{}
		d.graph[msg.waiter] = out
	}
	out[msg.holder] = struct{}{}
}

func (d *detector) deleteNode(id string) {
	delete(d.graph, id)
	for waiter, out := range d.graph {
		delete(out, id)
		if len(out) == 0 {
			delete(d.graph, waiter)
		}
	}
}

// findCycle runs an iterative, colour-marked DFS over deterministic node
// and edge orderings and returns one cycle as the ordered node list whose
// last element waits on its first.
func (d *detector) findCycle() []string {
	const (
		white = 0
		gray  = 1
		black = 2
	)
	color := make(map[string]int, len(d.graph))
	stack := make([]string, 0, len(d.graph))
	onStack := make(map[string]int, len(d.graph))

	roots := sortedKeys(d.graph)
	for _, root := range roots {
		if color[root] != white {
			continue
		}
		type frame struct {
			node string
			next int
		}
		dfs := []frame{{node: root}}
		color[root] = gray
		stack = append(stack, root)
		onStack[root] = len(stack) - 1

		for len(dfs) > 0 {
			top := &dfs[len(dfs)-1]
			neighbours := sortedSetKeys(d.graph[top.node])
			if top.next >= len(neighbours) {
				color[top.node] = black
				delete(onStack, top.node)
				stack = stack[:len(stack)-1]
				dfs = dfs[:len(dfs)-1]
				continue
			}
			next := neighbours[top.next]
			top.next++
			switch color[next] {
			case white:
				color[next] = gray
				stack = append(stack, next)
				onStack[next] = len(stack) - 1
				dfs = append(dfs, frame{node: next})
			case gray:
				start := onStack[next]
				cycle := append([]string(nil), stack[start:]...)
				return cycle
			}
		}
	}
	return nil
}

// pickVictim returns the lowest-priority cycle member, breaking ties with
// the lexicographically larger transaction ID.
func (d *detector) pickVictim(cycle []string) string {
	d.lt.mu.Lock()
	defer d.lt.mu.Unlock()

	victim := cycle[0]
	for _, id := range cycle[1:] {
		if victimLess(d.lt.txns, id, victim) {
			victim = id
		}
	}
	return victim
}

// breakCycle aborts the victim under the lock table mutex. The abort
// releases the victim's intents, closes its done channel and wakes every
// waiter in the blocked chain; its graph edges are then removed so the
// cycle cannot be re-detected.
func (d *detector) breakCycle(victim string) {
	d.lt.mu.Lock()
	txn, ok := d.lt.txns[victim]
	if ok && txn.status == TxnActive {
		d.lt.abortLocked(txn)
	}
	d.lt.mu.Unlock()
	d.deleteNode(victim)
}

func sortedKeys(m map[string]map[string]struct{}) []string {
	out := make([]string, 0, len(m))
	for k := range m {
		out = append(out, k)
	}
	return sortStrings(out)
}

func sortedSetKeys(m map[string]struct{}) []string {
	out := make([]string, 0, len(m))
	for k := range m {
		out = append(out, k)
	}
	return sortStrings(out)
}

// sortStrings keeps the detector dependency-free (no slices package
// requirement on older toolchains) and graph sizes modest.
func sortStrings(out []string) []string {
	for i := 1; i < len(out); i++ {
		for j := i; j > 0 && out[j-1] > out[j]; j-- {
			out[j-1], out[j] = out[j], out[j-1]
		}
	}
	return out
}
