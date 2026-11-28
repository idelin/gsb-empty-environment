import type { AdmissionDecision, ClusterQueueConfig, CohortConfig, CohortTreeNode, EngineSnapshot, LendingLedgerEntry, PreemptionPlan, QuotaEngineOptions, QueueView, ResourceInput, ResourceVector, ScheduleResult, SubmissionResult, SubmitOptions, Workload, WorkloadSpec, WorkloadStatus } from "./types.js";
export declare class QuotaEngine {
    private readonly cohorts;
    private readonly queues;
    private readonly jobs;
    private readonly pendingIds;
    private readonly autoSchedule;
    private readonly autoPreempt;
    private readonly maxPreemptionVictims;
    private readonly maxPreemptionSearchNodes;
    private submitSequence;
    private admissionSequence;
    constructor(options?: QuotaEngineOptions);
    addCohort(cohort: CohortConfig | string, parentName?: string | null): void;
    addClusterQueue(config: ClusterQueueConfig): void;
    addQueue(config: ClusterQueueConfig): void;
    /**
     * Applies a hot quota/config update. Lowering nominalQuota never evicts a
     * running workload; it freezes new borrowing for that ClusterQueue.
     */
    updateClusterQueue(name: string, patch: Partial<Omit<ClusterQueueConfig, "name">>): QueueView;
    setNominalQuota(name: string, nominalQuota: ResourceInput): QueueView;
    updateQuota(name: string, nominalQuota: ResourceInput): QueueView;
    setBorrowingLimit(name: string, borrowingLimit: ResourceInput): QueueView;
    setLendingLimit(name: string, lendingLimit: ResourceInput): QueueView;
    /** Explicitly resumes borrowing after a quota-down freeze. */
    allowBorrowing(name: string): QueueView;
    resumeBorrowing(name: string): QueueView;
    unfreezeBorrowing(name: string): QueueView;
    enqueue(spec: WorkloadSpec): SubmissionResult;
    submit(spec: WorkloadSpec, options?: SubmitOptions): SubmissionResult;
    submitWorkload(spec: WorkloadSpec, options?: SubmitOptions): SubmissionResult;
    submitJob(spec: WorkloadSpec, options?: SubmitOptions): SubmissionResult;
    addWorkload(spec: WorkloadSpec, options?: SubmitOptions): SubmissionResult;
    tryAdmit(spec: WorkloadSpec, options?: SubmitOptions): SubmissionResult;
    admit(spec: WorkloadSpec, options?: SubmitOptions): SubmissionResult;
    schedule(options?: {
        preempt?: boolean;
    }): ScheduleResult;
    reconcile(options?: {
        preempt?: boolean;
    }): ScheduleResult;
    admitPending(options?: {
        preempt?: boolean;
    }): ScheduleResult;
    canAdmit(spec: WorkloadSpec | Workload): AdmissionDecision;
    evaluateAdmission(spec: WorkloadSpec | Workload): AdmissionDecision;
    previewAdmission(spec: WorkloadSpec | Workload): AdmissionDecision;
    findPreemptionPlan(spec: WorkloadSpec | Workload): PreemptionPlan;
    planPreemption(spec: WorkloadSpec | Workload): PreemptionPlan;
    completeWorkload(id: string): Workload | undefined;
    completeJob(id: string): Workload | undefined;
    evictWorkload(id: string, reason?: string): Workload | undefined;
    removeWorkload(id: string): Workload | undefined;
    removeJob(id: string): Workload | undefined;
    getWorkload(id: string): Workload | undefined;
    getJob(id: string): Workload | undefined;
    getWorkloads(): Workload[];
    getJobs(): Workload[];
    getPendingWorkloads(): Workload[];
    sortPendingWorkloads(): Workload[];
    getPendingJobs(): Workload[];
    admitPendingWorkloads(options?: {
        preempt?: boolean;
    }): ScheduleResult;
    getClusterQueue(name: string): QueueView;
    getQueue(name: string): QueueView;
    listClusterQueues(): QueueView[];
    getClusterQueues(): QueueView[];
    getUsage(name: string): ResourceVector;
    getCohorts(): CohortConfig[];
    getLendingLedger(): LendingLedgerEntry[];
    getCohortTree(): CohortTreeNode[];
    snapshot(): EngineSnapshot;
    private createRecord;
    private asWorkload;
    private normalizeQueueConfig;
    private normalizePreemption;
    private requireName;
    private requireQueue;
    private pendingRecords;
    private admissionKey;
    private admitRecord;
    private usageSnapshot;
    private usageWithVictims;
    private evaluateNormalized;
    private lendingFeasible;
    private lendingLimitOf;
    private borrowingLimitOf;
    private sharingMembers;
    private cohortRoot;
    private collectDescendantQueues;
    private findPlanForNormalized;
    private preemptionAllowed;
    private decisionReason;
    private computeLendingLedger;
    private queueView;
    private knownResources;
    private toSubmissionResult;
    private cloneWorkload;
}
export declare function createQuotaEngine(options?: QuotaEngineOptions): QuotaEngine;
export declare function createKueueEngine(options?: QuotaEngineOptions): QuotaEngine;
export declare function createEngine(options?: QuotaEngineOptions): QuotaEngine;
export type { AdmissionDecision, ClusterQueueConfig, CohortConfig, CohortTreeNode, EngineSnapshot, LendingLedgerEntry, PreemptionPlan, QueueView, QuotaEngineOptions, ScheduleResult, SubmissionResult, Workload, WorkloadSpec, WorkloadStatus, };
