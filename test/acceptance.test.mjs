import assert from "node:assert/strict";
import test from "node:test";

import { QuotaEngine } from "../dist/index.js";

function engineWith(queues, options = {}) {
  return new QuotaEngine({
    cohorts: [{ name: "shared" }],
    clusterQueues: queues,
    ...options,
  });
}

function workload(id, clusterQueue, requests, priority = 0) {
  return { id, clusterQueue, requests, priority };
}

test("lendingLimit caps idle quota that other queues may borrow", () => {
  const engine = engineWith([
    {
      name: "A",
      cohort: "shared",
      nominalQuota: { cpu: 100 },
      lendingLimit: { cpu: 40 },
    },
    {
      name: "B",
      cohort: "shared",
      nominalQuota: { cpu: 100 },
      borrowingLimit: { cpu: 100 },
    },
  ]);

  const rejected = engine.submit(workload("b-141", "B", { cpu: 141 }));
  assert.equal(rejected.status, "pending");
  assert.equal(rejected.decision.details.cpu.blockedBy, "cohortCapacity");
  assert.equal(engine.getClusterQueue("B").used.cpu, 0);

  const admitted = engine.submit(workload("b-140", "B", { cpu: 140 }));
  assert.equal(admitted.status, "admitted");
  assert.equal(engine.getClusterQueue("B").borrowed.cpu, 40);
  assert.equal(engine.getClusterQueue("A").lendingAvailable.cpu, 0);
});

test("borrowingLimit is enforced independently from sharing capacity", () => {
  const engine = engineWith([
    {
      name: "A",
      cohort: "shared",
      nominalQuota: { cpu: 100 },
      lendingLimit: { cpu: 100 },
    },
    {
      name: "B",
      cohort: "shared",
      nominalQuota: { cpu: 100 },
      borrowingLimit: { cpu: 20 },
    },
  ]);

  assert.equal(engine.submit(workload("too-big", "B", { cpu: 121 })).status, "pending");
  assert.equal(engine.submit(workload("edge", "B", { cpu: 120 })).status, "admitted");
  assert.equal(engine.getClusterQueue("B").borrowed.cpu, 20);
});

test("multi-dimensional accounting treats each resource independently", () => {
  const engine = engineWith([
    {
      name: "A",
      cohort: "shared",
      nominalQuota: { cpu: 100, memory: 100, gpu: 4 },
      lendingLimit: { cpu: 20, memory: 20, gpu: 4 },
    },
    {
      name: "B",
      cohort: "shared",
      nominalQuota: { cpu: 100, memory: 100, gpu: 4 },
      borrowingLimit: { cpu: 20, memory: 20, gpu: 2 },
    },
  ]);

  const admitted = engine.submit(
    workload("gpu-borrower", "B", { cpu: 90, memory: 20, gpu: 5 }),
  );
  assert.equal(admitted.status, "admitted");
  const queueB = engine.getClusterQueue("B");
  assert.equal(queueB.borrowed.cpu, 0);
  assert.equal(queueB.borrowed.gpu, 1);

  const overGpu = engine.submit(
    workload("gpu-over-limit", "B", { cpu: 0, memory: 0, gpu: 2 }),
  );
  assert.equal(overGpu.status, "pending");
  assert.equal(overGpu.decision.details.gpu.blockedBy, "borrowingLimit");
  assert.equal(overGpu.decision.details.cpu.blockedBy, null);
});

test("reclaim evicts only a borrowing sibling and protects a non-borrowing sibling", () => {
  const engine = engineWith([
    {
      name: "A",
      cohort: "shared",
      nominalQuota: { cpu: 10, gpu: 4 },
      lendingLimit: { cpu: 10, gpu: 4 },
      preemption: {
        reclaimWithinCohort: "LowerPriority",
        withinClusterQueue: "Never",
      },
    },
    {
      name: "B",
      cohort: "shared",
      nominalQuota: { cpu: 10, gpu: 4 },
      borrowingLimit: { cpu: 10, gpu: 4 },
      lendingLimit: { cpu: 10, gpu: 4 },
    },
    {
      name: "C",
      cohort: "shared",
      nominalQuota: { cpu: 10, gpu: 4 },
      lendingLimit: { cpu: 10, gpu: 4 },
    },
  ]);

  assert.equal(
    engine.submit(workload("a-base", "A", { gpu: 3 }, 5)).status,
    "admitted",
  );
  assert.equal(
    engine.submit(workload("b-borrow", "B", { cpu: 10, gpu: 5 }, 1)).status,
    "admitted",
  );
  assert.equal(
    engine.submit(workload("c-own", "C", { cpu: 10, gpu: 4 }, 1)).status,
    "admitted",
  );

  const result = engine.submit(workload("a-reclaim", "A", { gpu: 1 }, 10));
  assert.equal(result.status, "admitted");
  assert.deepEqual(result.victims.map((victim) => victim.id), ["b-borrow"]);
  assert.equal(engine.getWorkload("c-own")?.status, "admitted");
  assert.equal(engine.getWorkload("b-borrow")?.status, "evicted");
});

test("a queue borrowing only on GPU does not expose CPU-unborrowed jobs to reclaim", () => {
  const engine = engineWith([
    {
      name: "A",
      cohort: "shared",
      nominalQuota: { cpu: 100, gpu: 4 },
      lendingLimit: { cpu: 100, gpu: 4 },
      preemption: {
        reclaimWithinCohort: "LowerPriority",
        withinClusterQueue: "Never",
      },
    },
    {
      name: "B",
      cohort: "shared",
      nominalQuota: { cpu: 100, gpu: 4 },
      borrowingLimit: { cpu: 100, gpu: 4 },
    },
  ]);

  assert.equal(
    engine.submit(workload("a-cpu", "A", { cpu: 100, gpu: 0 }, 2)).status,
    "admitted",
  );
  assert.equal(
    engine.submit(workload("b-gpu-borrow", "B", { cpu: 100, gpu: 5 }, 1)).status,
    "admitted",
  );

  const result = engine.submit(
    workload("a-cpu-reclaim", "A", { cpu: 5, gpu: 0 }, 10),
  );
  assert.equal(result.status, "pending");
  assert.equal(result.preempted, false);
  assert.equal(engine.getWorkload("b-gpu-borrow")?.status, "admitted");
});

test("pending admission order is priority first and then lower DRF share", () => {
  const engine = engineWith(
    [
      { name: "A", cohort: "shared", nominalQuota: { cpu: 100 } },
      { name: "B", cohort: "shared", nominalQuota: { cpu: 100 } },
    ],
    { autoSchedule: false },
  );

  engine.enqueue(workload("low-priority", "A", { cpu: 1 }, 1));
  engine.enqueue(workload("large-share", "A", { cpu: 80 }, 5));
  engine.enqueue(workload("small-share", "B", { cpu: 20 }, 5));
  assert.deepEqual(
    engine.getPendingWorkloads().map((item) => item.id),
    ["small-share", "large-share", "low-priority"],
  );
});

test("same-priority reclaim favors newest admission in the highest-borrowing queue", () => {
  const engine = engineWith([
    {
      name: "A",
      cohort: "shared",
      nominalQuota: { cpu: 100, gpu: 4 },
      lendingLimit: { cpu: 20, gpu: 4 },
      preemption: { reclaimWithinCohort: "Any" },
    },
    {
      name: "B",
      cohort: "shared",
      nominalQuota: { cpu: 100, gpu: 4 },
      borrowingLimit: { cpu: 20, gpu: 4 },
    },
  ]);

  assert.equal(
    engine.submit(workload("a-base", "A", { cpu: 100, gpu: 3 }, 1)).status,
    "admitted",
  );
  assert.equal(
    engine.submit(workload("b-old", "B", { cpu: 1, gpu: 4 }, 1)).status,
    "admitted",
  );
  assert.equal(
    engine.submit(workload("b-new", "B", { cpu: 1, gpu: 1 }, 1)).status,
    "admitted",
  );

  const result = engine.submit(workload("a-reclaim", "A", { cpu: 0, gpu: 1 }, 1));
  assert.equal(result.status, "admitted");
  assert.deepEqual(result.victims.map((victim) => victim.id), ["b-new"]);
});

test("nominal quota hot-down keeps jobs, freezes borrowing, and updates the ledger", () => {
  const engine = engineWith([
    {
      name: "A",
      cohort: "shared",
      nominalQuota: { cpu: 100 },
      lendingLimit: { cpu: 40 },
    },
    {
      name: "B",
      cohort: "shared",
      nominalQuota: { cpu: 100 },
      borrowingLimit: { cpu: 40 },
    },
    {
      name: "C",
      cohort: "shared",
      nominalQuota: { cpu: 100 },
      lendingLimit: { cpu: 100 },
    },
  ]);

  assert.equal(engine.submit(workload("b-borrow", "B", { cpu: 120 })).status, "admitted");
  assert.equal(engine.getWorkload("b-borrow")?.status, "admitted");
  assert.equal(engine.getLendingLedger().length > 0, true);

  const updated = engine.setNominalQuota("B", { cpu: 90 });
  assert.equal(updated.nominalQuota.cpu, 90);
  assert.equal(updated.borrowingFrozen, true);
  assert.equal(updated.borrowed.cpu, 30);
  assert.equal(engine.getWorkload("b-borrow")?.status, "admitted");

  const frozen = engine.submit(workload("b-new-borrow", "B", { cpu: 1 }));
  assert.equal(frozen.status, "pending");
  assert.equal(frozen.decision.details.cpu.blockedBy, "frozenBorrowing");

  const withinOwn = engine.setNominalQuota("B", { cpu: 115 });
  assert.equal(withinOwn.borrowingFrozen, true);
  const stillFrozen = engine.submit(workload("b-borrow-after-rise", "B", { cpu: 1 }));
  assert.equal(stillFrozen.status, "pending");
  assert.equal(stillFrozen.decision.details.cpu.blockedBy, "frozenBorrowing");
  engine.allowBorrowing("B");
  assert.equal(engine.submit(workload("b-after-reset", "B", { cpu: 1 })).status, "admitted");
});

test("nested cohorts share at the root and expose a hierarchy", () => {
  const engine = new QuotaEngine({
    cohorts: [
      { name: "root" },
      { name: "left", parent: "root" },
      { name: "right", parent: "root" },
    ],
    clusterQueues: [
      { name: "A", cohort: "left", nominalQuota: { cpu: 10 } },
      {
        name: "B",
        cohort: "right",
        nominalQuota: { cpu: 10 },
        borrowingLimit: { cpu: 5 },
      },
    ],
  });

  assert.equal(engine.submit(workload("borrow-nested", "B", { cpu: 15 })).status, "admitted");
  const tree = engine.getCohortTree();
  assert.equal(tree[0].name, "root");
  assert.deepEqual(tree[0].children.map((child) => child.name), ["left", "right"]);
  assert.equal(tree[0].nominalQuota.cpu, 20);
});

test("rejected admission is atomic and leaves usage unchanged", () => {
  const engine = new QuotaEngine({
    clusterQueues: [{ name: "solo", nominalQuota: { cpu: 10, gpu: 1 } }],
  });
  assert.equal(
    engine.submit(workload("base", "solo", { cpu: 8, gpu: 1 })).status,
    "admitted",
  );
  const failed = engine.submit(workload("atomic", "solo", { cpu: 1, gpu: 1 }));
  assert.equal(failed.status, "pending");
  const queue = engine.getClusterQueue("solo");
  assert.equal(queue.used.cpu, 8);
  assert.equal(queue.used.gpu, 1);
});

test("Kubernetes-style quantity strings are normalized without dependencies", () => {
  const engine = new QuotaEngine({
    clusterQueues: [
      {
        name: "solo",
        nominalQuota: { cpu: "2", memory: "1Gi", gpu: "1" },
      },
    ],
  });
  const result = engine.submit({
    id: "quantity",
    clusterQueue: "solo",
    requests: { cpu: "500m", memory: "512Mi", gpu: 1 },
  });
  assert.equal(result.status, "admitted");
  assert.equal(result.workload.requests.cpu, 0.5);
  assert.equal(result.workload.requests.memory, 512 * 1024 ** 2);
  assert.equal(engine.getClusterQueue("solo").used.memory, 512 * 1024 ** 2);
});

test("reclaim minimizes victim count before victim priority", () => {
  const engine = engineWith([
    {
      name: "A",
      cohort: "shared",
      nominalQuota: { gpu: 10 },
      lendingLimit: { gpu: 10 },
      preemption: {
        reclaimWithinCohort: "LowerPriority",
        withinClusterQueue: "Never",
      },
    },
    {
      name: "B",
      cohort: "shared",
      nominalQuota: { gpu: 10 },
      borrowingLimit: { gpu: 10 },
    },
  ]);

  assert.equal(
    engine.submit(workload("a-base", "A", { gpu: 9 }, 10)).status,
    "admitted",
  );
  assert.equal(
    engine.submit(workload("b-small-1", "B", { gpu: 0.5 }, 0)).status,
    "admitted",
  );
  assert.equal(
    engine.submit(workload("b-small-2", "B", { gpu: 0.5 }, 0)).status,
    "admitted",
  );
  assert.equal(
    engine.submit(workload("b-large", "B", { gpu: 2 }, 1)).status,
    "admitted",
  );
  assert.equal(
    engine.submit(workload("b-base", "B", { gpu: 8 }, 2)).status,
    "admitted",
  );

  const result = engine.submit(workload("a-two", "A", { gpu: 2 }, 20));
  assert.equal(result.status, "admitted");
  assert.deepEqual(result.victims.map((victim) => victim.id), ["b-large"]);
  assert.equal(engine.getWorkload("b-small-1")?.status, "admitted");
  assert.equal(engine.getWorkload("b-small-2")?.status, "admitted");
});

test("preemption planning is side-effect free and revalidates every dimension", () => {
  const engine = engineWith([
    {
      name: "A",
      cohort: "shared",
      nominalQuota: { cpu: 10, gpu: 2 },
      lendingLimit: { cpu: 10, gpu: 2 },
      preemption: {
        reclaimWithinCohort: "LowerPriority",
        withinClusterQueue: "Never",
      },
    },
    {
      name: "B",
      cohort: "shared",
      nominalQuota: { cpu: 10, gpu: 2 },
      borrowingLimit: { cpu: 10, gpu: 2 },
    },
  ]);

  assert.equal(
    engine.submit(workload("a-base", "A", { cpu: 10, gpu: 1 }, 5)).status,
    "admitted",
  );
  assert.equal(
    engine.submit(workload("b-borrow", "B", { cpu: 10, gpu: 2.5 }, 1)).status,
    "admitted",
  );

  const before = engine.snapshot();
  const plan = engine.findPreemptionPlan({
    id: "candidate",
    clusterQueue: "A",
    priority: 10,
    requests: { cpu: 0, gpu: 1 },
  });
  assert.deepEqual(engine.snapshot(), before);
  assert.equal(plan.feasible, true);
  assert.deepEqual(plan.victims.map((victim) => victim.id), ["b-borrow"]);
  assert.equal(plan.freed.gpu, 2.5);
});
