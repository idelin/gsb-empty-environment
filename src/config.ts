import {
  AckPolicy,
  DeliverPolicy,
  DiscardPolicy,
  RetentionPolicy,
  type ConsumerConfig,
  type ResolvedConsumerConfig,
  type ResolvedStreamConfig,
  type StreamConfig,
} from "./types.js";
import { JetStreamError } from "./errors.js";
import { validateSubject } from "./subjects.js";

function normalizedKey(key: string): string {
  return key.toLowerCase().replace(/[^a-z0-9]/g, "");
}

function configReader(config: Record<string, unknown>): {
  get: (...keys: string[]) => unknown;
  has: (...keys: string[]) => boolean;
} {
  const entries = new Map<string, unknown>();
  for (const [key, value] of Object.entries(config)) {
    entries.set(normalizedKey(key), value);
  }

  const find = (keys: string[]): [boolean, unknown] => {
    for (const key of keys) {
      if (Object.prototype.hasOwnProperty.call(config, key)) {
        return [true, config[key]];
      }
    }
    for (const key of keys) {
      const normalized = normalizedKey(key);
      if (entries.has(normalized)) {
        return [true, entries.get(normalized)];
      }
    }
    return [false, undefined];
  };

  return {
    get: (...keys: string[]) => find(keys)[1],
    has: (...keys: string[]) => find(keys)[0],
  };
}

function enumToken(value: unknown): string {
  return String(value).toLowerCase().replace(/[^a-z0-9]/g, "");
}

function numberValue(
  value: unknown,
  fallback: number,
  field: string,
  minimum = 0,
): number {
  if (value === undefined || value === null || value === "") {
    return fallback;
  }
  const parsed = typeof value === "number" ? value : Number(value);
  if (!Number.isFinite(parsed) || parsed < minimum) {
    throw new JetStreamError(
      "INVALID_CONFIG",
      `${field} must be a number greater than or equal to ${minimum}`,
    );
  }
  return parsed;
}

function booleanValue(value: unknown, fallback = false): boolean {
  if (value === undefined || value === null) {
    return fallback;
  }
  return Boolean(value);
}

function stringValue(value: unknown): string | undefined {
  if (value === undefined || value === null || value === "") {
    return undefined;
  }
  return String(value);
}

function normalizeRetention(value: unknown): RetentionPolicy {
  const token = enumToken(value ?? "limits");
  if (token === "limits" || token === "limit" || token === "limitspolicy") {
    return RetentionPolicy.Limits;
  }
  if (token === "interest" || token === "interestpolicy") {
    return RetentionPolicy.Interest;
  }
  if (
    token === "workqueue" ||
    token === "workqueuepolicy" ||
    token === "work"
  ) {
    return RetentionPolicy.WorkQueue;
  }
  throw new JetStreamError(
    "INVALID_CONFIG",
    `unsupported retention policy: ${String(value)}`,
  );
}

function normalizeDiscard(value: unknown): DiscardPolicy {
  const token = enumToken(value ?? "old");
  if (token === "old" || token === "discardold" || token === "discardoldpolicy") {
    return DiscardPolicy.Old;
  }
  if (token === "new" || token === "discardnew" || token === "discardnewpolicy") {
    return DiscardPolicy.New;
  }
  throw new JetStreamError(
    "INVALID_CONFIG",
    `unsupported discard policy: ${String(value)}`,
  );
}

export function normalizeAckPolicy(value: unknown): AckPolicy {
  const token = enumToken(value ?? "explicit");
  if (token === "none" || token === "acknone" || token === "noack") {
    return AckPolicy.None;
  }
  if (token === "explicit" || token === "ackexplicit") {
    return AckPolicy.Explicit;
  }
  if (token === "all" || token === "ackall") {
    return AckPolicy.All;
  }
  throw new JetStreamError(
    "INVALID_CONFIG",
    `unsupported acknowledgement policy: ${String(value)}`,
  );
}

export function normalizeDeliverPolicy(value: unknown): DeliverPolicy {
  const token = enumToken(value ?? "all");
  if (token === "all" || token === "deliverall") {
    return DeliverPolicy.All;
  }
  if (token === "last" || token === "deliverlast") {
    return DeliverPolicy.Last;
  }
  if (token === "new" || token === "delivernew") {
    return DeliverPolicy.New;
  }
  if (
    token === "bystartseq" ||
    token === "bystartsequence" ||
    token === "deliverbystartseq" ||
    token === "deliverbystartsequence" ||
    token === "startseq" ||
    token === "startsequence"
  ) {
    return DeliverPolicy.ByStartSequence;
  }
  if (
    token === "bystarttime" ||
    token === "deliverbystarttime" ||
    token === "starttime"
  ) {
    return DeliverPolicy.ByStartTime;
  }
  if (
    token === "lastpersubject" ||
    token === "deliverlastpersubject" ||
    token === "lastpersubj"
  ) {
    return DeliverPolicy.LastPerSubject;
  }
  throw new JetStreamError(
    "INVALID_CONFIG",
    `unsupported deliver policy: ${String(value)}`,
  );
}

function stringArray(value: unknown): string[] {
  if (value === undefined || value === null) {
    return [];
  }
  const values = Array.isArray(value) ? value : [value];
  return values
    .map((entry) => String(entry))
    .filter((entry) => entry.length > 0);
}

export function normalizeStreamConfig(
  input: StreamConfig | string,
  suppliedConfig?: StreamConfig,
): ResolvedStreamConfig {
  const config: Record<string, unknown> =
    typeof input === "string"
      ? { ...(suppliedConfig ?? {}), name: input }
      : { ...(input as Record<string, unknown>) };
  const read = configReader(config);

  const name = stringValue(read.get("name", "streamName"));
  if (!name) {
    throw new JetStreamError("INVALID_CONFIG", "stream name is required");
  }

  let subjects = stringArray(read.get("subjects"));
  if (subjects.length === 0) {
    subjects = stringArray(read.get("subject"));
  }
  if (subjects.length === 0) {
    throw new JetStreamError(
      "INVALID_CONFIG",
      `stream ${name} must define at least one subject`,
    );
  }
  for (const subject of subjects) {
    try {
      validateSubject(subject, true);
    } catch (error) {
      throw new JetStreamError(
        "INVALID_SUBJECT",
        `invalid stream subject ${subject}: ${(error as Error).message}`,
      );
    }
  }

  const maxAge = numberValue(
    read.get("maxAge", "max_age", "age"),
    0,
    "maxAge",
  );
  const duplicateWindow = numberValue(
    read.get("duplicateWindow", "duplicate_window", "dedupeWindow"),
    120_000,
    "duplicateWindow",
  );

  return {
    ...config,
    name,
    subjects: [...new Set(subjects)],
    retention: normalizeRetention(read.get("retention", "retentionPolicy")),
    maxMsgs: numberValue(read.get("maxMsgs", "max_msgs"), 0, "maxMsgs"),
    maxBytes: numberValue(read.get("maxBytes", "max_bytes"), 0, "maxBytes"),
    maxAge,
    maxMsgsPerSubject: numberValue(
      read.get("maxMsgsPerSubject", "max_msgs_per_subject", "maxPerSubject"),
      0,
      "maxMsgsPerSubject",
    ),
    maxMsgSize: numberValue(
      read.get("maxMsgSize", "max_msg_size"),
      0,
      "maxMsgSize",
    ),
    discard: normalizeDiscard(read.get("discard", "discardPolicy")),
    duplicateWindow,
    allowDirect: booleanValue(read.get("allowDirect", "allow_direct")),
  };
}

export function normalizeConsumerConfig(
  input: ConsumerConfig | string,
  suppliedConfig?: ConsumerConfig,
): ResolvedConsumerConfig {
  const config: Record<string, unknown> =
    typeof input === "string"
      ? { ...(suppliedConfig ?? {}), name: input }
      : { ...(input as Record<string, unknown>) };
  const read = configReader(config);

  const suppliedName = stringValue(
    read.get("name", "durableName", "durable_name", "durable"),
  );
  const filterSubjects = [
    ...stringArray(read.get("filterSubjects", "filter_subjects")),
    ...stringArray(read.get("filterSubject", "filter_subject")),
  ];

  const uniqueFilters: string[] = [];
  for (const filter of filterSubjects) {
    if (!uniqueFilters.includes(filter)) {
      uniqueFilters.push(filter);
    }
  }
  for (const filter of uniqueFilters) {
    try {
      validateSubject(filter, true);
    } catch (error) {
      throw new JetStreamError(
        "INVALID_SUBJECT",
        `invalid consumer filter ${filter}: ${(error as Error).message}`,
      );
    }
  }

  const rawStartTime = read.get("optStartTime", "opt_start_time");
  let optStartTime: number | undefined;
  if (rawStartTime instanceof Date) {
    optStartTime = rawStartTime.getTime();
  } else if (typeof rawStartTime === "string") {
    const parsed = Date.parse(rawStartTime);
    if (!Number.isFinite(parsed)) {
      throw new JetStreamError(
        "INVALID_CONFIG",
        `invalid optStartTime: ${rawStartTime}`,
      );
    }
    optStartTime = parsed;
  } else if (rawStartTime !== undefined && rawStartTime !== null) {
    optStartTime = numberValue(rawStartTime, 0, "optStartTime");
  }

  const rawBackoff = read.get("backoff", "backOff");
  const backoff = stringArray(rawBackoff).map((entry) => {
    const parsed = Number(entry);
    if (!Number.isFinite(parsed) || parsed < 0) {
      throw new JetStreamError(
        "INVALID_CONFIG",
        "backoff values must be non-negative numbers",
      );
    }
    return parsed;
  });
  if (Array.isArray(rawBackoff) && backoff.length !== rawBackoff.length) {
    throw new JetStreamError(
      "INVALID_CONFIG",
      "backoff values must be non-negative numbers",
    );
  }

  const ackPolicy = normalizeAckPolicy(
    booleanValue(read.get("ackNone"), false)
      ? "none"
      : read.get("ackPolicy", "ack_policy"),
  );
  const deliverPolicy = normalizeDeliverPolicy(
    read.get("deliverPolicy", "deliver_policy"),
  );
  const optStartSeq = numberValue(
    read.get(
      "optStartSeq",
      "opt_start_seq",
      "optStartSequence",
      "opt_start_sequence",
    ),
    0,
    "optStartSeq",
  );

  return {
    ...config,
    name: suppliedName ?? "",
    durableName: suppliedName,
    filterSubjects: uniqueFilters,
    ackPolicy,
    deliverPolicy,
    optStartSeq,
    optStartTime,
    ackWait:
      numberValue(read.get("ackWait", "ack_wait"), 30_000, "ackWait") ||
      30_000,
    maxDeliver: numberValue(
      read.get("maxDeliver", "max_deliver"),
      -1,
      "maxDeliver",
      -1,
    ),
    maxAckPending:
      numberValue(
        read.get("maxAckPending", "max_ack_pending"),
        1_000,
        "maxAckPending",
      ) || 1_000,
    maxWaiting: numberValue(
      read.get("maxWaiting", "max_waiting"),
      512,
      "maxWaiting",
    ),
    backoff,
    deliverSubject: stringValue(
      read.get("deliverSubject", "deliver_subject"),
    ),
  };
}
