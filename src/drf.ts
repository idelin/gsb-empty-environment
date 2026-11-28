import { EPSILON, valueOf } from "./resources.js";
import type { ResourceVector } from "./types.js";

/**
 * Dominant Resource Fairness share: the largest allocated fraction of any
 * resource. A zero capacity with positive allocation has infinite share.
 */
export function dominantResourceShare(
  allocation: ResourceVector,
  capacity: ResourceVector,
): number {
  let share = 0;
  const names = new Set([...Object.keys(allocation), ...Object.keys(capacity)]);
  for (const name of names) {
    const allocated = valueOf(allocation, name);
    const available = valueOf(capacity, name);
    if (available <= EPSILON) {
      if (allocated > EPSILON) return Number.POSITIVE_INFINITY;
      continue;
    }
    share = Math.max(share, allocated / available);
  }
  return share;
}

export function addForShare(
  used: ResourceVector,
  requests: ResourceVector,
): ResourceVector {
  const result: ResourceVector = { ...used };
  for (const [name, value] of Object.entries(requests)) {
    result[name] = valueOf(result, name) + value;
  }
  return result;
}

export interface WorkloadOrderKey {
  priority: number;
  dominantShare: number;
  submitSequence: number;
  id: string;
}

/**
 * Admission order: higher priority first, then lower DRF dominant share,
 * then FIFO, then stable workload id.
 */
export function compareAdmissionOrder(
  left: WorkloadOrderKey,
  right: WorkloadOrderKey,
): number {
  if (left.priority !== right.priority) return right.priority - left.priority;
  if (left.dominantShare !== right.dominantShare) {
    if (left.dominantShare === Number.POSITIVE_INFINITY) return 1;
    if (right.dominantShare === Number.POSITIVE_INFINITY) return -1;
    return left.dominantShare - right.dominantShare;
  }
  if (left.submitSequence !== right.submitSequence) {
    return left.submitSequence - right.submitSequence;
  }
  return left.id.localeCompare(right.id);
}

export interface VictimOrderKey {
  priority: number;
  queueShare: number;
  workloadShare: number;
  admissionSequence: number;
  id: string;
}

/**
 * Victim order: lower priority first, then the most over-share borrowing
 * queue/job, then the most recently admitted workload.
 */
export function compareVictimOrder(
  left: VictimOrderKey,
  right: VictimOrderKey,
): number {
  if (left.priority !== right.priority) return left.priority - right.priority;
  if (left.queueShare !== right.queueShare) return right.queueShare - left.queueShare;
  if (left.admissionSequence !== right.admissionSequence) {
    return right.admissionSequence - left.admissionSequence;
  }
  if (left.workloadShare !== right.workloadShare) {
    return right.workloadShare - left.workloadShare;
  }
  return left.id.localeCompare(right.id);
}
