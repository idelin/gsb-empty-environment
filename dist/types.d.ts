export type ResourceName = string;
/** A resource vector. All values are finite, non-negative numbers. */
export type ResourceVector = Record<ResourceName, number>;
/** Numeric quantities may be supplied as numbers or plain numeric strings. */
export type ResourceInput = Record<ResourceName, number | string>;
export type PreemptionPolicy = "Never" | "LowerPriority" | "Any";
export interface PreemptionConfig {
    reclaimWithinCohort?: PreemptionPolicy;
    withinClusterQueue?: PreemptionPolicy;
}
export interface CohortConfig {
    name: string;
    parent?: string | null;
}
export interface ClusterQueueConfig {
    name: string;
    cohort?: string | null;
    nominalQuota: ResourceInput;
    borrowingLimit?: ResourceInput;
    lendingLimit?: ResourceInput;
    preemption?: PreemptionConfig;
    /** Convenience top-level alias for preemption.reclaimWithinCohort. */
    reclaimWithinCohort?: PreemptionPolicy;
    /** Convenience top-level alias for preemption.withinClusterQueue. */
    withinClusterQueue?: PreemptionPolicy;
}
export interface WorkloadSpec {
    id: string;
    clusterQueue?: string;
    /** Alias for clusterQueue. */
    queue?: string;
    priority?: number;
    requests?: ResourceInput;
    /** Alias for requests. */
    resources?: ResourceInput;
    labels?: Record<string, string>;
    submitTime?: number;
}
export type WorkloadStatus = "pending" | "admitted" | "evicted" | "completed";
export interface Workload {
    id: string;
    clusterQueue: string;
    /** Alias for clusterQueue. */
    queue: string;
    priority: number;
    requests: ResourceVector;
    labels: Record<string, string>;
    submitTime: number;
    status: WorkloadStatus;
    admissionSequence?: number;
    admittedAt?: number;
    evictionReason?: string;
}
export interface NormalizedClusterQueueConfig {
    name: string;
    cohort: string | null;
    nominalQuota: ResourceVector;
    /** Missing resources have no explicit limit (Infinity at evaluation time). */
    borrowingLimit: ResourceVector;
    lendingLimit: ResourceVector;
    preemption: Required<PreemptionConfig>;
}
export interface QuotaEngineOptions {
    cohorts?: Array<CohortConfig | string>;
    clusterQueues?: ClusterQueueConfig[];
    /**
     * Schedule immediately after submit/enqueue. Defaults to true.
     * Pending jobs are always considered in priority + DRF order.
     */
    autoSchedule?: boolean;
    /** Try reclaim preemption when a workload cannot fit. Defaults to true. */
    autoPreempt?: boolean;
    /** Safety bound for exhaustive minimum-victim search. Defaults to 64. */
    maxPreemptionVictims?: number;
    /** Search-node safety bound. Defaults to 250000. */
    maxPreemptionSearchNodes?: number;
}
export interface QueueView {
    name: string;
    cohort: string | null;
    cohortRoot: string | null;
    nominalQuota: ResourceVector;
    borrowingLimit: ResourceVector;
    lendingLimit: ResourceVector;
    preemption: Required<PreemptionConfig>;
    used: ResourceVector;
    borrowed: ResourceVector;
    lendingAvailable: ResourceVector;
    borrowingFrozen: boolean;
    activeJobs: number;
    pendingJobs: number;
}
export interface AdmissionDecision {
    allowed: boolean;
    reason: string;
    blockedResources: ResourceName[];
    borrowed: ResourceVector;
    borrowingFrozen: boolean;
    hardLimitBlocked: boolean;
    details: Record<ResourceName, {
        used: number;
        requested: number;
        nominal: number;
        borrowingLimit: number;
        borrowedAfter: number;
        blockedBy: "never" | "borrowingLimit" | "cohortCapacity" | "frozenBorrowing" | null;
    }>;
}
export interface PreemptionPlan {
    feasible: boolean;
    victims: Workload[];
    blockedResources: ResourceName[];
    freed: ResourceVector;
    reason: string;
    searchedNodes?: number;
}
export interface SubmissionResult {
    workload: Workload;
    /** Alias for workload. */
    job: Workload;
    status: WorkloadStatus;
    admitted: boolean;
    pending: boolean;
    preempted: boolean;
    victims: Workload[];
    reason: string;
    decision: AdmissionDecision;
    plan?: PreemptionPlan;
}
export interface SubmitOptions {
    schedule?: boolean;
    preempt?: boolean;
}
export interface ScheduleResult {
    admitted: Workload[];
    pending: Workload[];
    preempted: Workload[];
}
export interface LendingLedgerEntry {
    cohort: string | null;
    resource: ResourceName;
    lender: string;
    borrower: string;
    amount: number;
}
export interface CohortTreeNode {
    name: string;
    parent: string | null;
    children: CohortTreeNode[];
    clusterQueues: string[];
    nominalQuota: ResourceVector;
    used: ResourceVector;
}
export interface EngineSnapshot {
    cohorts: CohortTreeNode[];
    clusterQueues: QueueView[];
    workloads: Workload[];
    pending: Workload[];
    lendingLedger: LendingLedgerEntry[];
}
export interface QuotaEngineConfig extends QuotaEngineOptions {
}
