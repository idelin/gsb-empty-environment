import { compareAdmissionOrder, compareVictimOrder, dominantResourceShare } from "./drf.js";
import { solveLending } from "./max-flow.js";
import {
  EPSILON,
  addVectors,
  cloneVector,
  normalizeVector,
  resourceUnion,
  subtractVectors,
  valueOf,
  zeroVector,
} from "./resources.js";
import type {
  AdmissionDecision,
  ClusterQueueConfig,
  CohortConfig,
  CohortTreeNode,
  EngineSnapshot,
  LendingLedgerEntry,
  NormalizedClusterQueueConfig,
  PreemptionConfig,
  PreemptionPlan,
  PreemptionPolicy,
  QuotaEngineOptions,
  QueueView,
  ResourceInput,
  ResourceName,
  ResourceVector,
  ScheduleResult,
  SubmissionResult,
  SubmitOptions,
  Workload,
  WorkloadSpec,
  WorkloadStatus,
} from "./types.js";

interface QueueState {
  config: NormalizedClusterQueueConfig;
  borrowingFrozen: boolean;
}

interface JobRecord {
  workload: Workload;
  submittedSequence: number;
  lastDecision?: AdmissionDecision;
  lastPlan?: PreemptionPlan;
  lastVictims: string[];
  lastReason?: string;
}

interface CandidateVictim {
  record: JobRecord;
  queueShare: number;
  workloadShare: number;
}

const POLICY_VALUES = new Set<PreemptionPolicy>(["Never", "LowerPriority", "Any"]);

export class QuotaEngine {
  private readonly cohorts = new Map<string, CohortConfig>();
  private readonly queues = new Map<string, QueueState>();
  private readonly jobs = new Map<string, JobRecord>();
  private readonly pendingIds = new Set<string>();
  private readonly autoSchedule: boolean;
  private readonly autoPreempt: boolean;
  private readonly maxPreemptionVictims: number;
  private readonly maxPreemptionSearchNodes: number;
  private submitSequence = 0;
  private admissionSequence = 0;

  constructor(options: QuotaEngineOptions = {}) {
    this.autoSchedule = options.autoSchedule ?? true;
    this.autoPreempt = options.autoPreempt ?? true;
    this.maxPreemptionVictims = Math.max(1, options.maxPreemptionVictims ?? 64);
    this.maxPreemptionSearchNodes = Math.max(
      1,
      options.maxPreemptionSearchNodes ?? 250_000,
    );

    const cohortInputs = (options.cohorts ?? []).map((cohort) =>
      typeof cohort === "string" ? { name: cohort } : cohort
    );
    for (const cohort of cohortInputs) {
      const name = this.requireName(cohort.name, "cohort name");
      if (this.cohorts.has(name)) {
        throw new Error(`Cohort already exists: ${name}`);
      }
      this.cohorts.set(name, { name, parent: null });
    }
    for (const cohort of cohortInputs) {
      const name = this.requireName(cohort.name, "cohort name");
      const parent = cohort.parent ?? null;
      if (parent === name) {
        throw new Error(`Cohort cannot be its own parent: ${name}`);
      }
      if (parent !== null && !this.cohorts.has(parent)) {
        throw new Error(`Parent cohort does not exist: ${parent}`);
      }
      this.cohorts.set(name, { name, parent });
    }
    for (const clusterQueue of options.clusterQueues ?? []) {
      this.addClusterQueue(clusterQueue);
    }
  }

  addCohort(cohort: CohortConfig | string, parentName?: string | null): void {
    if (typeof cohort === "string") cohort = { name: cohort, parent: parentName };
    const name = this.requireName(cohort.name, "cohort name");
    if (this.cohorts.has(name)) {
      throw new Error(`Cohort already exists: ${name}`);
    }
    const parent = cohort.parent ?? null;
    if (parent !== null && parent !== name && !this.cohorts.has(parent)) {
      throw new Error(`Parent cohort does not exist: ${parent}`);
    }
    if (parent === name) {
      throw new Error(`Cohort cannot be its own parent: ${name}`);
    }
    this.cohorts.set(name, { name, parent });
  }

  addClusterQueue(config: ClusterQueueConfig): void {
    const normalized = this.normalizeQueueConfig(config);
    if (this.queues.has(normalized.name)) {
      throw new Error(`ClusterQueue already exists: ${normalized.name}`);
    }
    if (normalized.cohort !== null && !this.cohorts.has(normalized.cohort)) {
      throw new Error(
        `Cohort does not exist for ClusterQueue ${normalized.name}: ${normalized.cohort}`,
      );
    }
    this.queues.set(normalized.name, {
      config: normalized,
      borrowingFrozen: false,
    });
  }

  addQueue(config: ClusterQueueConfig): void {
    this.addClusterQueue(config);
  }

  /**
   * Applies a hot quota/config update. Lowering nominalQuota never evicts a
   * running workload; it freezes new borrowing for that ClusterQueue.
   */
  updateClusterQueue(
    name: string,
    patch: Partial<Omit<ClusterQueueConfig, "name">>,
  ): QueueView {
    const state = this.requireQueue(name);
    const previousNominal = state.config.nominalQuota;
    let nominalReduced = false;

    if (patch.nominalQuota !== undefined) {
      const incoming = normalizeVector(
        patch.nominalQuota,
        `${name}.nominalQuota`,
      );
      nominalReduced = Object.entries(incoming).some(
        ([resource, value]) => value < valueOf(previousNominal, resource) - EPSILON,
      );
      state.config.nominalQuota = {
        ...state.config.nominalQuota,
        ...incoming,
      };
    }
    if (patch.borrowingLimit !== undefined) {
      state.config.borrowingLimit = {
        ...state.config.borrowingLimit,
        ...normalizeVector(patch.borrowingLimit, `${name}.borrowingLimit`),
      };
    }
    if (patch.lendingLimit !== undefined) {
      state.config.lendingLimit = {
        ...state.config.lendingLimit,
        ...normalizeVector(patch.lendingLimit, `${name}.lendingLimit`),
      };
    }
    if (patch.cohort !== undefined) {
      const cohort = patch.cohort === null ? null : this.requireName(
        patch.cohort,
        `${name}.cohort`,
      );
      if (cohort !== null && !this.cohorts.has(cohort)) {
        throw new Error(`Cohort does not exist: ${cohort}`);
      }
      state.config.cohort = cohort;
    }
    if (patch.preemption !== undefined) {
      state.config.preemption = this.normalizePreemption(
        patch.preemption,
        `${name}.preemption`,
        state.config.preemption,
      );
    }
    if (nominalReduced) state.borrowingFrozen = true;
    return this.getClusterQueue(name);
  }

  setNominalQuota(name: string, nominalQuota: ResourceInput): QueueView {
    return this.updateClusterQueue(name, { nominalQuota });
  }

  updateQuota(name: string, nominalQuota: ResourceInput): QueueView {
    return this.setNominalQuota(name, nominalQuota);
  }

  setBorrowingLimit(name: string, borrowingLimit: ResourceInput): QueueView {
    return this.updateClusterQueue(name, { borrowingLimit });
  }

  setLendingLimit(name: string, lendingLimit: ResourceInput): QueueView {
    return this.updateClusterQueue(name, { lendingLimit });
  }

  /** Explicitly resumes borrowing after a quota-down freeze. */
  allowBorrowing(name: string): QueueView {
    this.requireQueue(name).borrowingFrozen = false;
    return this.getClusterQueue(name);
  }

  resumeBorrowing(name: string): QueueView {
    return this.allowBorrowing(name);
  }

  unfreezeBorrowing(name: string): QueueView {
    return this.allowBorrowing(name);
  }

  enqueue(spec: WorkloadSpec): SubmissionResult {
    const record = this.createRecord(spec);
    this.pendingIds.add(record.workload.id);
    const usage = this.usageSnapshot();
    record.lastDecision = this.evaluateNormalized(record.workload, usage);
    return this.toSubmissionResult(record);
  }

  submit(spec: WorkloadSpec, options: SubmitOptions = {}): SubmissionResult {
    const record = this.createRecord(spec);
    this.pendingIds.add(record.workload.id);

    const shouldSchedule = options.schedule ?? this.autoSchedule;
    if (shouldSchedule) {
      this.schedule({ preempt: options.preempt ?? this.autoPreempt });
    } else {
      const usage = this.usageSnapshot();
      record.lastDecision = this.evaluateNormalized(record.workload, usage);
    }
    return this.toSubmissionResult(record);
  }

  submitWorkload(spec: WorkloadSpec, options: SubmitOptions = {}): SubmissionResult {
    return this.submit(spec, options);
  }

  submitJob(spec: WorkloadSpec, options: SubmitOptions = {}): SubmissionResult {
    return this.submit(spec, options);
  }

  addWorkload(spec: WorkloadSpec, options: SubmitOptions = {}): SubmissionResult {
    return this.submit(spec, options);
  }

  tryAdmit(spec: WorkloadSpec, options: SubmitOptions = {}): SubmissionResult {
    return this.submit(spec, { schedule: true, preempt: options.preempt ?? true });
  }

  admit(spec: WorkloadSpec, options: SubmitOptions = {}): SubmissionResult {
    return this.tryAdmit(spec, options);
  }

  schedule(options: { preempt?: boolean } = {}): ScheduleResult {
    const usePreemption = options.preempt ?? this.autoPreempt;
    const admitted: Workload[] = [];
    const preempted: Workload[] = [];

    while (true) {
      const pending = this.pendingRecords();
      if (pending.length === 0) break;

      let acted = false;
      for (const record of pending) {
        if (record.workload.status !== "pending") continue;
        const usage = this.usageSnapshot();
        const decision = this.evaluateNormalized(record.workload, usage);
        record.lastDecision = decision;

        if (decision.allowed) {
          record.lastReason = decision.reason;
          this.admitRecord(record);
          admitted.push(this.cloneWorkload(record.workload));
          acted = true;
          break;
        }

        if (!usePreemption) continue;
        const plan = this.findPlanForNormalized(record.workload, usage, decision);
        record.lastPlan = plan;
        if (!plan.feasible) continue;

        for (const victim of plan.victims) {
          const victimRecord = this.jobs.get(victim.id);
          if (!victimRecord || victimRecord.workload.status !== "admitted") continue;
          victimRecord.workload.status = "evicted";
          victimRecord.workload.evictionReason = `preempted for ${record.workload.id}`;
          preempted.push(this.cloneWorkload(victimRecord.workload));
        }
        record.lastVictims = plan.victims.map((victim) => victim.id);
        record.lastReason = `admitted after reclaiming ${plan.victims.length} victim(s)`;
        record.lastDecision = {
          ...decision,
          allowed: true,
          reason: record.lastReason,
          blockedResources: [],
        };
        this.admitRecord(record);
        admitted.push(this.cloneWorkload(record.workload));
        acted = true;
        break;
      }

      if (!acted) break;
    }

    return {
      admitted,
      pending: this.getPendingWorkloads(),
      preempted,
    };
  }

  reconcile(options: { preempt?: boolean } = {}): ScheduleResult {
    return this.schedule(options);
  }

  admitPending(options: { preempt?: boolean } = {}): ScheduleResult {
    return this.schedule(options);
  }

  canAdmit(spec: WorkloadSpec | Workload): AdmissionDecision {
    const workload = this.asWorkload(spec);
    return this.evaluateNormalized(workload, this.usageSnapshot());
  }

  evaluateAdmission(spec: WorkloadSpec | Workload): AdmissionDecision {
    return this.canAdmit(spec);
  }

  previewAdmission(spec: WorkloadSpec | Workload): AdmissionDecision {
    return this.canAdmit(spec);
  }

  findPreemptionPlan(spec: WorkloadSpec | Workload): PreemptionPlan {
    const workload = this.asWorkload(spec);
    const usage = this.usageSnapshot();
    const decision = this.evaluateNormalized(workload, usage);
    return this.findPlanForNormalized(workload, usage, decision);
  }

  planPreemption(spec: WorkloadSpec | Workload): PreemptionPlan {
    return this.findPreemptionPlan(spec);
  }

  completeWorkload(id: string): Workload | undefined {
    const record = this.jobs.get(id);
    if (!record) return undefined;
    if (record.workload.status === "admitted") {
      record.workload.status = "completed";
    } else if (record.workload.status === "pending") {
      record.workload.status = "completed";
      this.pendingIds.delete(id);
    }
    return this.cloneWorkload(record.workload);
  }

  completeJob(id: string): Workload | undefined {
    return this.completeWorkload(id);
  }

  evictWorkload(id: string, reason = "evicted by user"): Workload | undefined {
    const record = this.jobs.get(id);
    if (!record) return undefined;
    if (record.workload.status === "pending") {
      record.workload.status = "evicted";
      record.workload.evictionReason = reason;
      this.pendingIds.delete(id);
    } else if (record.workload.status === "admitted") {
      record.workload.status = "evicted";
      record.workload.evictionReason = reason;
    }
    return this.cloneWorkload(record.workload);
  }

  removeWorkload(id: string): Workload | undefined {
    return this.completeWorkload(id);
  }

  removeJob(id: string): Workload | undefined {
    return this.completeWorkload(id);
  }

  getWorkload(id: string): Workload | undefined {
    const record = this.jobs.get(id);
    return record ? this.cloneWorkload(record.workload) : undefined;
  }

  getJob(id: string): Workload | undefined {
    return this.getWorkload(id);
  }

  getWorkloads(): Workload[] {
    return [...this.jobs.values()].map((record) =>
      this.cloneWorkload(record.workload)
    );
  }

  getJobs(): Workload[] {
    return this.getWorkloads();
  }

  getPendingWorkloads(): Workload[] {
    return this.pendingRecords().map((record) =>
      this.cloneWorkload(record.workload)
    );
  }

  sortPendingWorkloads(): Workload[] {
    return this.getPendingWorkloads();
  }

  getPendingJobs(): Workload[] {
    return this.getPendingWorkloads();
  }

  admitPendingWorkloads(options: { preempt?: boolean } = {}): ScheduleResult {
    return this.schedule(options);
  }

  getClusterQueue(name: string): QueueView {
    const state = this.requireQueue(name);
    const usage = this.usageSnapshot();
    const ledger = this.computeLendingLedger(usage);
    return this.queueView(name, state, usage, ledger);
  }

  getQueue(name: string): QueueView {
    return this.getClusterQueue(name);
  }

  listClusterQueues(): QueueView[] {
    const usage = this.usageSnapshot();
    const ledger = this.computeLendingLedger(usage);
    return [...this.queues.entries()].map(([name, state]) =>
      this.queueView(name, state, usage, ledger)
    );
  }

  getClusterQueues(): QueueView[] {
    return this.listClusterQueues();
  }

  getUsage(name: string): ResourceVector {
    return this.getClusterQueue(name).used;
  }

  getCohorts(): CohortConfig[] {
    return [...this.cohorts.values()].map((cohort) => ({ ...cohort }));
  }

  getLendingLedger(): LendingLedgerEntry[] {
    return this.computeLendingLedger(this.usageSnapshot());
  }

  getCohortTree(): CohortTreeNode[] {
    const usage = this.usageSnapshot();
    const resources = this.knownResources();
    const buildNode = (name: string): CohortTreeNode => {
      const cohort = this.cohorts.get(name);
      if (!cohort) throw new Error(`Unknown cohort: ${name}`);
      const children = [...this.cohorts.values()]
        .filter((candidate) => candidate.parent === name)
        .map((candidate) => buildNode(candidate.name));
      const directQueues = [...this.queues.entries()]
        .filter(([, state]) => state.config.cohort === name)
        .map(([queueName]) => queueName);
      const descendantQueues = this.collectDescendantQueues(name);
      const nominal = zeroVector(resources);
      const aggregateUsed = zeroVector(resources);
      for (const queueName of descendantQueues) {
        const state = this.queues.get(queueName);
        if (!state) continue;
        for (const resource of resources) {
          nominal[resource] += valueOf(state.config.nominalQuota, resource);
          aggregateUsed[resource] += valueOf(
            usage.get(queueName) ?? {},
            resource,
          );
        }
      }
      return {
        name,
        parent: cohort.parent ?? null,
        children,
        clusterQueues: directQueues,
        nominalQuota: nominal,
        used: aggregateUsed,
      };
    };

    return [...this.cohorts.values()]
      .filter((cohort) => cohort.parent === null || cohort.parent === undefined)
      .map((cohort) => buildNode(cohort.name));
  }

  snapshot(): EngineSnapshot {
    const usage = this.usageSnapshot();
    const ledger = this.computeLendingLedger(usage);
    return {
      cohorts: this.getCohortTree(),
      clusterQueues: [...this.queues.entries()].map(([name, state]) =>
        this.queueView(name, state, usage, ledger)
      ),
      workloads: this.getWorkloads(),
      pending: this.getPendingWorkloads(),
      lendingLedger: ledger.map((entry) => ({ ...entry })),
    };
  }

  private createRecord(spec: WorkloadSpec): JobRecord {
    const workload = this.asWorkload(spec);
    if (this.jobs.has(workload.id)) {
      throw new Error(`Workload id already exists: ${workload.id}`);
    }
    this.submitSequence += 1;
    workload.submitTime = spec.submitTime ?? this.submitSequence;
    const record: JobRecord = {
      workload,
      submittedSequence: this.submitSequence,
      lastVictims: [],
    };
    this.jobs.set(workload.id, record);
    return record;
  }

  private asWorkload(spec: WorkloadSpec | Workload): Workload {
    const queueName = spec.clusterQueue ?? ("queue" in spec ? spec.queue : undefined);
    if (!queueName) {
      throw new Error(`Workload ${spec.id} does not specify clusterQueue`);
    }
    this.requireQueue(queueName);
    const id = this.requireName(spec.id, "workload id");
    const priority = spec.priority ?? 0;
    if (!Number.isFinite(priority)) {
      throw new TypeError(`Workload ${id} priority must be finite`);
    }
    const rawRequests = spec.requests ??
      ("resources" in spec ? spec.resources : undefined);
    if (rawRequests === undefined) {
      throw new TypeError(`Workload ${id} must specify requests or resources`);
    }
    return {
      id,
      clusterQueue: queueName,
      queue: queueName,
      priority,
      requests: normalizeVector(
        rawRequests,
        `${id}.requests`,
      ),
      labels: { ...(spec.labels ?? {}) },
      submitTime: spec.submitTime ?? 0,
      status: "pending",
      ...("admissionSequence" in spec && spec.admissionSequence !== undefined
        ? { admissionSequence: spec.admissionSequence }
        : {}),
      ...("admittedAt" in spec && spec.admittedAt !== undefined
        ? { admittedAt: spec.admittedAt }
        : {}),
    };
  }

  private normalizeQueueConfig(config: ClusterQueueConfig): NormalizedClusterQueueConfig {
    const name = this.requireName(config.name, "ClusterQueue name");
    const cohort = config.cohort === null || config.cohort === undefined ||
        config.cohort === ""
      ? null
      : this.requireName(config.cohort, `${name}.cohort`);
    return {
      name,
      cohort,
      nominalQuota: normalizeVector(config.nominalQuota, `${name}.nominalQuota`),
      borrowingLimit: normalizeVector(
        config.borrowingLimit,
        `${name}.borrowingLimit`,
      ),
      lendingLimit: normalizeVector(config.lendingLimit, `${name}.lendingLimit`),
      preemption: this.normalizePreemption(
        {
          ...(config.preemption ?? {}),
          ...(config.reclaimWithinCohort !== undefined
            ? { reclaimWithinCohort: config.reclaimWithinCohort }
            : {}),
          ...(config.withinClusterQueue !== undefined
            ? { withinClusterQueue: config.withinClusterQueue }
            : {}),
        },
        `${name}.preemption`,
        { reclaimWithinCohort: "LowerPriority", withinClusterQueue: "LowerPriority" },
      ),
    };
  }

  private normalizePreemption(
    preemption: PreemptionConfig | undefined,
    label: string,
    defaults: Required<PreemptionConfig>,
  ): Required<PreemptionConfig> {
    const reclaim = preemption?.reclaimWithinCohort ?? defaults.reclaimWithinCohort;
    const within = preemption?.withinClusterQueue ?? defaults.withinClusterQueue;
    if (!POLICY_VALUES.has(reclaim)) {
      throw new TypeError(`${label}.reclaimWithinCohort is invalid`);
    }
    if (!POLICY_VALUES.has(within)) {
      throw new TypeError(`${label}.withinClusterQueue is invalid`);
    }
    return { reclaimWithinCohort: reclaim, withinClusterQueue: within };
  }

  private requireName(value: string, label: string): string {
    if (typeof value !== "string" || value.trim() === "") {
      throw new TypeError(`${label} must be a non-empty string`);
    }
    return value.trim();
  }

  private requireQueue(name: string): QueueState {
    const state = this.queues.get(name);
    if (!state) throw new Error(`Unknown ClusterQueue: ${name}`);
    return state;
  }

  private pendingRecords(): JobRecord[] {
    return [...this.pendingIds]
      .map((id) => this.jobs.get(id))
      .filter((record): record is JobRecord =>
        record !== undefined && record.workload.status === "pending"
      )
      .sort((left, right) => {
        return compareAdmissionOrder(
          this.admissionKey(left),
          this.admissionKey(right),
        );
      });
  }

  private admissionKey(record: JobRecord) {
    const usage = this.usageSnapshot();
    const used = usage.get(record.workload.clusterQueue) ?? {};
    const state = this.requireQueue(record.workload.clusterQueue);
    return {
      priority: record.workload.priority,
      dominantShare: dominantResourceShare(
        addVectors(used, record.workload.requests),
        state.config.nominalQuota,
      ),
      submitSequence: record.submittedSequence,
      id: record.workload.id,
    };
  }

  private admitRecord(record: JobRecord): void {
    this.admissionSequence += 1;
    record.workload.status = "admitted";
    record.workload.admissionSequence = this.admissionSequence;
    record.workload.admittedAt = Date.now();
    this.pendingIds.delete(record.workload.id);
  }

  private usageSnapshot(): Map<string, ResourceVector> {
    const usage = new Map<string, ResourceVector>();
    for (const queueName of this.queues.keys()) usage.set(queueName, {});
    for (const record of this.jobs.values()) {
      if (record.workload.status !== "admitted") continue;
      const current = usage.get(record.workload.clusterQueue) ?? {};
      usage.set(
        record.workload.clusterQueue,
        addVectors(current, record.workload.requests),
      );
    }
    return usage;
  }

  private usageWithVictims(
    base: ReadonlyMap<string, ResourceVector>,
    victims: readonly CandidateVictim[],
  ): Map<string, ResourceVector> {
    const result = new Map(base);
    for (const victim of victims) {
      const queueName = victim.record.workload.clusterQueue;
      const current = result.get(queueName) ?? {};
      result.set(
        queueName,
        subtractVectors(current, victim.record.workload.requests),
      );
    }
    return result;
  }

  private evaluateNormalized(
    workload: Workload,
    usage: ReadonlyMap<string, ResourceVector>,
  ): AdmissionDecision {
    const state = this.requireQueue(workload.clusterQueue);
    const used = usage.get(workload.clusterQueue) ?? {};
    const borrowed: ResourceVector = {};
    const details: AdmissionDecision["details"] = {};
    const blocked = new Set<ResourceName>();
    let hardLimitBlocked = false;
    const requestedResources = Object.entries(workload.requests)
      .filter(([, amount]) => amount > EPSILON)
      .map(([resource]) => resource);

    for (const resource of resourceUnion(workload.requests, used)) {
      const currentUsed = valueOf(used, resource);
      const requested = valueOf(workload.requests, resource);
      const nominal = valueOf(state.config.nominalQuota, resource);
      const borrowingLimit = this.borrowingLimitOf(state, resource);
      const borrowedBefore = Math.max(0, currentUsed - nominal);
      const borrowedAfter = Math.max(0, currentUsed + requested - nominal);
      const incrementalBorrowing = borrowedAfter - borrowedBefore;
      borrowed[resource] = borrowedAfter;

      let blockedBy: AdmissionDecision["details"][string]["blockedBy"] = null;
      if (requested > EPSILON) {
        if (currentUsed + requested > nominal + borrowingLimit + EPSILON) {
          blockedBy = "borrowingLimit";
          hardLimitBlocked = true;
        } else if (
          state.borrowingFrozen &&
          incrementalBorrowing > EPSILON
        ) {
          blockedBy = "frozenBorrowing";
          hardLimitBlocked = true;
        } else {
          const feasible = this.lendingFeasible(
            workload.clusterQueue,
            usage,
            resource,
            currentUsed + requested,
          );
          if (!feasible) {
            blockedBy = "cohortCapacity";
            if (this.sharingMembers(workload.clusterQueue).length <= 1) {
              hardLimitBlocked = true;
            }
          }
        }
      }

      if (blockedBy !== null) blocked.add(resource);
      details[resource] = {
        used: currentUsed,
        requested,
        nominal,
        borrowingLimit,
        borrowedAfter,
        blockedBy,
      };
    }

    const requestedBlocked = [...blocked].filter((resource) =>
      requestedResources.includes(resource)
    );
    const reason = requestedBlocked.length === 0
      ? "admitted: all requested resources fit"
      : `blocked: ${requestedBlocked.join(", ")}`;

    return {
      allowed: requestedBlocked.length === 0,
      reason,
      blockedResources: requestedBlocked,
      borrowed,
      borrowingFrozen: state.borrowingFrozen,
      hardLimitBlocked,
      details,
    };
  }

  private lendingFeasible(
    queueName: string,
    usage: ReadonlyMap<string, ResourceVector>,
    resource: ResourceName,
    targetUsageAfter: number,
  ): boolean {
    const members = this.sharingMembers(queueName);
    const capacities = new Map<string, number>();
    const demands = new Map<string, number>();
    for (const member of members) {
      const state = this.requireQueue(member);
      const memberUsage = member === queueName
        ? targetUsageAfter
        : valueOf(usage.get(member) ?? {}, resource);
      const nominal = valueOf(state.config.nominalQuota, resource);
      const spare = Math.min(
        Math.max(0, nominal - memberUsage),
        this.lendingLimitOf(state, resource),
      );
      capacities.set(member, spare);
      demands.set(member, Math.max(0, memberUsage - nominal));
    }
    return solveLending(capacities, demands).feasible;
  }

  private lendingLimitOf(state: QueueState, resource: ResourceName): number {
    return resource in state.config.lendingLimit
      ? valueOf(state.config.lendingLimit, resource)
      : Number.POSITIVE_INFINITY;
  }

  private borrowingLimitOf(state: QueueState, resource: ResourceName): number {
    return resource in state.config.borrowingLimit
      ? valueOf(state.config.borrowingLimit, resource)
      : Number.POSITIVE_INFINITY;
  }

  private sharingMembers(queueName: string): string[] {
    const state = this.requireQueue(queueName);
    if (state.config.cohort === null) return [queueName];
    const root = this.cohortRoot(state.config.cohort);
    return [...this.queues.entries()]
      .filter(([, candidate]) =>
        candidate.config.cohort !== null &&
        this.cohortRoot(candidate.config.cohort) === root
      )
      .map(([name]) => name);
  }

  private cohortRoot(cohortName: string): string {
    let current = cohortName;
    const visited = new Set<string>();
    while (true) {
      if (visited.has(current)) {
        throw new Error(`Cohort cycle detected at ${current}`);
      }
      visited.add(current);
      const cohort = this.cohorts.get(current);
      if (!cohort) throw new Error(`Unknown cohort: ${current}`);
      if (cohort.parent === null || cohort.parent === undefined) return current;
      current = cohort.parent;
    }
  }

  private collectDescendantQueues(cohortName: string): string[] {
    const names = new Set<string>();
    const visit = (name: string) => {
      for (const [queueName, state] of this.queues.entries()) {
        if (state.config.cohort === name) names.add(queueName);
      }
      for (const cohort of this.cohorts.values()) {
        if (cohort.parent === name) visit(cohort.name);
      }
    };
    visit(cohortName);
    return [...names];
  }

  private findPlanForNormalized(
    workload: Workload,
    usage: ReadonlyMap<string, ResourceVector>,
    decision: AdmissionDecision,
  ): PreemptionPlan {
    if (decision.allowed) {
      return {
        feasible: true,
        victims: [],
        blockedResources: [],
        freed: {},
        reason: "workload already fits",
      };
    }

    const blocked = decision.blockedResources;
    const targetState = this.requireQueue(workload.clusterQueue);
    const candidates: CandidateVictim[] = [];
    const siblingQueueNames = new Set<string>();
    if (targetState.config.cohort !== null) {
      for (const queueName of this.sharingMembers(workload.clusterQueue)) {
        if (queueName !== workload.clusterQueue) siblingQueueNames.add(queueName);
      }
    }

    for (const record of this.jobs.values()) {
      const victim = record.workload;
      if (victim.status !== "admitted" || victim.id === workload.id) continue;
      if (!blocked.some((resource) => valueOf(victim.requests, resource) > EPSILON)) {
        continue;
      }

      const ownQueue = victim.clusterQueue === workload.clusterQueue;
      if (ownQueue) {
        if (!this.preemptionAllowed(
          targetState.config.preemption.withinClusterQueue,
          victim.priority,
          workload.priority,
        )) {
          continue;
        }
      } else {
        if (!siblingQueueNames.has(victim.clusterQueue)) continue;
        if (!this.preemptionAllowed(
          targetState.config.preemption.reclaimWithinCohort,
          victim.priority,
          workload.priority,
        )) {
          continue;
        }
        const victimState = this.requireQueue(victim.clusterQueue);
        const victimUsage = usage.get(victim.clusterQueue) ?? {};
        const isBorrowingForBlockedResource = blocked.some((resource) =>
          valueOf(victim.requests, resource) > EPSILON &&
          valueOf(victimUsage, resource) >
            valueOf(victimState.config.nominalQuota, resource) + EPSILON
        );
        if (!isBorrowingForBlockedResource) continue;
      }

      const victimState = this.requireQueue(victim.clusterQueue);
      const victimUsage = usage.get(victim.clusterQueue) ?? {};
      candidates.push({
        record,
        queueShare: dominantResourceShare(
          victimUsage,
          victimState.config.nominalQuota,
        ),
        workloadShare: dominantResourceShare(
          victim.requests,
          victimState.config.nominalQuota,
        ),
      });
    }

    if (candidates.length === 0) {
      return {
        feasible: false,
        victims: [],
        blockedResources: blocked,
        freed: {},
        reason: this.decisionReason(decision, "no reclaimable borrowing workload"),
      };
    }

    candidates.sort((left, right) =>
      compareVictimOrder(
        {
          priority: left.record.workload.priority,
          queueShare: left.queueShare,
          workloadShare: left.workloadShare,
          admissionSequence: left.record.workload.admissionSequence ?? 0,
          id: left.record.workload.id,
        },
        {
          priority: right.record.workload.priority,
          queueShare: right.queueShare,
          workloadShare: right.workloadShare,
          admissionSequence: right.record.workload.admissionSequence ?? 0,
          id: right.record.workload.id,
        },
      )
    );

    const maxVictims = Math.min(candidates.length, this.maxPreemptionVictims);
    let searchedNodes = 0;
    for (let size = 1; size <= maxVictims; size += 1) {
      const selected: CandidateVictim[] = [];
      let found: CandidateVictim[] | undefined;

      const search = (start: number): boolean => {
        if (selected.length === size) {
          searchedNodes += 1;
          if (searchedNodes > this.maxPreemptionSearchNodes) return true;
          const trialUsage = this.usageWithVictims(usage, selected);
          const trialDecision = this.evaluateNormalized(workload, trialUsage);
          if (trialDecision.allowed) {
            found = [...selected];
            return true;
          }
          return false;
        }
        const remaining = size - selected.length;
        for (
          let index = start;
          index <= candidates.length - remaining;
          index += 1
        ) {
          selected.push(candidates[index]);
          if (search(index + 1)) return true;
          selected.pop();
        }
        return false;
      };

      search(0);
      if (found) {
        const freed: ResourceVector = {};
        for (const victim of found) {
          for (const [resource, amount] of Object.entries(
            victim.record.workload.requests,
          )) {
            freed[resource] = valueOf(freed, resource) + amount;
          }
        }
        const victims = found.map((victim) =>
          this.cloneWorkload(victim.record.workload)
        );
        return {
          feasible: true,
          victims,
          blockedResources: blocked,
          freed,
          reason: `reclaim feasible with ${victims.length} victim(s)`,
          searchedNodes,
        };
      }
      if (searchedNodes > this.maxPreemptionSearchNodes) {
        return {
          feasible: false,
          victims: [],
          blockedResources: blocked,
          freed: {},
          reason: "preemption search limit exceeded",
          searchedNodes,
        };
      }
    }

    return {
      feasible: false,
      victims: [],
      blockedResources: blocked,
      freed: {},
      reason: this.decisionReason(
        decision,
        "no minimum reclaim set satisfies all resource dimensions",
      ),
      searchedNodes,
    };
  }

  private preemptionAllowed(
    policy: PreemptionPolicy,
    victimPriority: number,
    incomingPriority: number,
  ): boolean {
    if (policy === "Never") return false;
    if (policy === "Any") return true;
    return victimPriority < incomingPriority;
  }

  private decisionReason(decision: AdmissionDecision, suffix: string): string {
    return `${decision.reason}; ${suffix}`;
  }

  private computeLendingLedger(
    usage: ReadonlyMap<string, ResourceVector>,
  ): LendingLedgerEntry[] {
    const resources = this.knownResources();
    const roots = new Set<string>();
    for (const state of this.queues.values()) {
      if (state.config.cohort !== null) {
        roots.add(this.cohortRoot(state.config.cohort));
      }
    }
    const entries: LendingLedgerEntry[] = [];
    for (const root of roots) {
      const members = [...this.queues.entries()]
        .filter(([, state]) =>
          state.config.cohort !== null &&
          this.cohortRoot(state.config.cohort) === root
        )
        .map(([name]) => name);
      for (const resource of resources) {
        const capacities = new Map<string, number>();
        const demands = new Map<string, number>();
        for (const member of members) {
          const state = this.requireQueue(member);
          const used = valueOf(usage.get(member) ?? {}, resource);
          const nominal = valueOf(state.config.nominalQuota, resource);
          capacities.set(
            member,
            Math.min(
              Math.max(0, nominal - used),
              this.lendingLimitOf(state, resource),
            ),
          );
          demands.set(member, Math.max(0, used - nominal));
        }
        const solution = solveLending(capacities, demands);
        for (const allocation of solution.allocations) {
          if (allocation.amount <= EPSILON) continue;
          entries.push({
            cohort: root,
            resource,
            lender: allocation.lender,
            borrower: allocation.borrower,
            amount: allocation.amount,
          });
        }
      }
    }
    return entries;
  }

  private queueView(
    name: string,
    state: QueueState,
    usage: ReadonlyMap<string, ResourceVector>,
    ledger: readonly LendingLedgerEntry[],
  ): QueueView {
    const resources = this.knownResources();
    const used = zeroVector(resources);
    for (const resource of resources) {
      used[resource] = valueOf(usage.get(name) ?? {}, resource);
    }
    const borrowed = zeroVector(resources);
    const lendingAvailable = zeroVector(resources);
    for (const resource of resources) {
      const nominal = valueOf(state.config.nominalQuota, resource);
      borrowed[resource] = Math.max(0, used[resource] - nominal);
      const spare = Math.min(
        Math.max(0, nominal - used[resource]),
        this.lendingLimitOf(state, resource),
      );
      const lent = ledger
        .filter((entry) =>
          entry.resource === resource && entry.lender === name
        )
        .reduce((sum, entry) => sum + entry.amount, 0);
      lendingAvailable[resource] = Math.max(0, spare - lent);
    }
    const activeJobs = [...this.jobs.values()].filter((record) =>
      record.workload.clusterQueue === name &&
      record.workload.status === "admitted"
    ).length;
    const pendingJobs = [...this.pendingIds].filter((id) =>
      this.jobs.get(id)?.workload.clusterQueue === name
    ).length;
    const cohort = state.config.cohort;
    return {
      name,
      cohort,
      cohortRoot: cohort === null ? null : this.cohortRoot(cohort),
      nominalQuota: cloneVector(state.config.nominalQuota),
      borrowingLimit: cloneVector(state.config.borrowingLimit),
      lendingLimit: cloneVector(state.config.lendingLimit),
      preemption: { ...state.config.preemption },
      used,
      borrowed,
      lendingAvailable,
      borrowingFrozen: state.borrowingFrozen,
      activeJobs,
      pendingJobs,
    };
  }

  private knownResources(): ResourceName[] {
    const vectors: ResourceVector[] = [];
    for (const state of this.queues.values()) {
      vectors.push(state.config.nominalQuota);
      vectors.push(state.config.borrowingLimit);
      vectors.push(state.config.lendingLimit);
    }
    for (const record of this.jobs.values()) {
      vectors.push(record.workload.requests);
    }
    return resourceUnion(...vectors);
  }

  private toSubmissionResult(record: JobRecord): SubmissionResult {
    const workload = this.cloneWorkload(record.workload);
    const decision = record.lastDecision ??
      this.evaluateNormalized(record.workload, this.usageSnapshot());
    const victims = record.lastVictims
      .map((id) => this.jobs.get(id))
      .filter((victim): victim is JobRecord => victim !== undefined)
      .map((victim) => this.cloneWorkload(victim.workload));
    return {
      workload,
      job: workload,
      status: workload.status,
      admitted: workload.status === "admitted",
      pending: workload.status === "pending",
      preempted: victims.length > 0,
      victims,
      reason: record.lastReason ?? decision.reason,
      decision,
      ...(record.lastPlan ? { plan: record.lastPlan } : {}),
    };
  }

  private cloneWorkload(workload: Workload): Workload {
    return {
      ...workload,
      requests: cloneVector(workload.requests),
      labels: { ...workload.labels },
    };
  }
}

export function createQuotaEngine(options: QuotaEngineOptions = {}): QuotaEngine {
  return new QuotaEngine(options);
}

export function createKueueEngine(options: QuotaEngineOptions = {}): QuotaEngine {
  return new QuotaEngine(options);
}

export function createEngine(options: QuotaEngineOptions = {}): QuotaEngine {
  return new QuotaEngine(options);
}
export type {
  AdmissionDecision,
  ClusterQueueConfig,
  CohortConfig,
  CohortTreeNode,
  EngineSnapshot,
  LendingLedgerEntry,
  PreemptionPlan,
  QueueView,
  QuotaEngineOptions,
  ScheduleResult,
  SubmissionResult,
  Workload,
  WorkloadSpec,
  WorkloadStatus,
};
