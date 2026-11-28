export interface LendingSolution {
    feasible: boolean;
    demand: number;
    supplied: number;
    allocations: Array<{
        lender: string;
        borrower: string;
        amount: number;
    }>;
}
/**
 * Solves whether every borrower's over-nominal demand can be supplied by
 * other queues' spare nominal quota without crossing their lending limits.
 * A queue may never lend to itself.
 */
export declare function solveLending(capacities: ReadonlyMap<string, number>, demands: ReadonlyMap<string, number>): LendingSolution;
