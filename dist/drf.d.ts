import type { ResourceVector } from "./types.js";
/**
 * Dominant Resource Fairness share: the largest allocated fraction of any
 * resource. A zero capacity with positive allocation has infinite share.
 */
export declare function dominantResourceShare(allocation: ResourceVector, capacity: ResourceVector): number;
export declare function addForShare(used: ResourceVector, requests: ResourceVector): ResourceVector;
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
export declare function compareAdmissionOrder(left: WorkloadOrderKey, right: WorkloadOrderKey): number;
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
export declare function compareVictimOrder(left: VictimOrderKey, right: VictimOrderKey): number;
