class Dinic {
    graph;
    level;
    nextEdge;
    constructor(nodeCount) {
        this.graph = Array.from({ length: nodeCount }, () => []);
        this.level = new Array(nodeCount).fill(-1);
        this.nextEdge = new Array(nodeCount).fill(0);
    }
    addEdge(from, to, capacity, metadata) {
        const forward = {
            to,
            reverse: this.graph[to].length,
            capacity,
            initialCapacity: capacity,
            lender: metadata?.lender,
            borrower: metadata?.borrower,
        };
        const backward = {
            to: from,
            reverse: this.graph[from].length,
            capacity: 0,
            initialCapacity: 0,
        };
        this.graph[from].push(forward);
        this.graph[to].push(backward);
    }
    buildLevels(source, sink) {
        this.level.fill(-1);
        this.level[source] = 0;
        const queue = [source];
        for (let head = 0; head < queue.length; head += 1) {
            const node = queue[head];
            for (const edge of this.graph[node]) {
                if (edge.capacity > 1e-12 && this.level[edge.to] === -1) {
                    this.level[edge.to] = this.level[node] + 1;
                    queue.push(edge.to);
                }
            }
        }
        return this.level[sink] !== -1;
    }
    sendFlow(node, sink, amount) {
        if (node === sink)
            return amount;
        for (let edgeIndex = this.nextEdge[node]; edgeIndex < this.graph[node].length; edgeIndex += 1) {
            this.nextEdge[node] = edgeIndex;
            const edge = this.graph[node][edgeIndex];
            if (edge.capacity <= 1e-12 ||
                this.level[edge.to] !== this.level[node] + 1) {
                continue;
            }
            const sent = this.sendFlow(edge.to, sink, Math.min(amount, edge.capacity));
            if (sent > 1e-12) {
                edge.capacity -= sent;
                this.graph[edge.to][edge.reverse].capacity += sent;
                return sent;
            }
        }
        this.nextEdge[node] = this.graph[node].length;
        return 0;
    }
    maxFlow(source, sink) {
        let total = 0;
        while (this.buildLevels(source, sink)) {
            this.nextEdge.fill(0);
            let sent = 0;
            do {
                sent = this.sendFlow(source, sink, Number.MAX_SAFE_INTEGER);
                if (sent > 1e-12)
                    total += sent;
            } while (sent > 1e-12);
        }
        return total;
    }
    allocations() {
        const result = [];
        for (const edges of this.graph) {
            for (const edge of edges) {
                if (!edge.lender || !edge.borrower)
                    continue;
                const amount = edge.initialCapacity - edge.capacity;
                if (amount > 1e-12) {
                    result.push({
                        lender: edge.lender,
                        borrower: edge.borrower,
                        amount,
                    });
                }
            }
        }
        return result;
    }
}
/**
 * Solves whether every borrower's over-nominal demand can be supplied by
 * other queues' spare nominal quota without crossing their lending limits.
 * A queue may never lend to itself.
 */
export function solveLending(capacities, demands) {
    const lenders = [...capacities.keys()];
    const borrowers = [...demands.keys()];
    const source = 0;
    const lenderOffset = 1;
    const borrowerOffset = lenderOffset + lenders.length;
    const sink = borrowerOffset + borrowers.length;
    const flow = new Dinic(sink + 1);
    let totalDemand = 0;
    for (let index = 0; index < lenders.length; index += 1) {
        const capacity = capacities.get(lenders[index]) ?? 0;
        if (capacity > 1e-12) {
            flow.addEdge(source, lenderOffset + index, capacity);
        }
    }
    for (let borrowerIndex = 0; borrowerIndex < borrowers.length; borrowerIndex += 1) {
        const borrower = borrowers[borrowerIndex];
        const demand = demands.get(borrower) ?? 0;
        if (demand <= 1e-12)
            continue;
        totalDemand += demand;
        flow.addEdge(borrowerOffset + borrowerIndex, sink, demand);
        for (let lenderIndex = 0; lenderIndex < lenders.length; lenderIndex += 1) {
            const lender = lenders[lenderIndex];
            if (lender === borrower)
                continue;
            const capacity = capacities.get(lender) ?? 0;
            if (capacity <= 1e-12)
                continue;
            flow.addEdge(lenderOffset + lenderIndex, borrowerOffset + borrowerIndex, Math.min(capacity, demand), { lender, borrower });
        }
    }
    const supplied = flow.maxFlow(source, sink);
    return {
        feasible: totalDemand - supplied <= 1e-7,
        demand: totalDemand,
        supplied,
        allocations: flow.allocations(),
    };
}
