export const RetentionPolicy = {
  Limits: "limits",
  Interest: "interest",
  WorkQueue: "workqueue",
  LimitsPolicy: "limits",
  InterestPolicy: "interest",
  WorkQueuePolicy: "workqueue",
} as const;

export type RetentionPolicy =
  (typeof RetentionPolicy)[keyof typeof RetentionPolicy];

export const DiscardPolicy = {
  Old: "old",
  New: "new",
  DiscardOld: "old",
  DiscardNew: "new",
} as const;

export type DiscardPolicy =
  (typeof DiscardPolicy)[keyof typeof DiscardPolicy];

export const AckPolicy = {
  None: "none",
  Explicit: "explicit",
  All: "all",
  AckNone: "none",
  AckExplicit: "explicit",
  AckAll: "all",
} as const;

export type AckPolicy = (typeof AckPolicy)[keyof typeof AckPolicy];

export const DeliverPolicy = {
  All: "all",
  Last: "last",
  New: "new",
  ByStartSequence: "by_start_sequence",
  ByStartTime: "by_start_time",
  LastPerSubject: "last_per_subject",
  DeliverAll: "all",
  DeliverLast: "last",
  DeliverNew: "new",
  DeliverByStartSeq: "by_start_sequence",
  DeliverByStartSequence: "by_start_sequence",
  DeliverByStartTime: "by_start_time",
  DeliverLastPerSubject: "last_per_subject",
} as const;

export const Limits = RetentionPolicy.Limits;
export const Interest = RetentionPolicy.Interest;
export const WorkQueue = RetentionPolicy.WorkQueue;
export const LimitsPolicy = RetentionPolicy.Limits;
export const InterestPolicy = RetentionPolicy.Interest;
export const WorkQueuePolicy = RetentionPolicy.WorkQueue;
export const DiscardOld = DiscardPolicy.Old;
export const DiscardNew = DiscardPolicy.New;
export const DiscardOldPolicy = DiscardPolicy.Old;
export const DiscardNewPolicy = DiscardPolicy.New;
export const AckNone = AckPolicy.None;
export const AckExplicit = AckPolicy.Explicit;
export const AckAll = AckPolicy.All;
export const AckNonePolicy = AckPolicy.None;
export const AckExplicitPolicy = AckPolicy.Explicit;
export const AckAllPolicy = AckPolicy.All;
export const DeliverAll = DeliverPolicy.All;
export const DeliverLast = DeliverPolicy.Last;
export const DeliverNew = DeliverPolicy.New;
export const DeliverByStartSeq = DeliverPolicy.ByStartSequence;
export const DeliverByStartSequence = DeliverPolicy.ByStartSequence;
export const DeliverLastPerSubject = DeliverPolicy.LastPerSubject;

export type DeliverPolicy =
  (typeof DeliverPolicy)[keyof typeof DeliverPolicy];

export type Headers = Record<string, string>;

export interface StreamState {
  messages: number;
  bytes: number;
  firstSeq: number;
  lastSeq: number;
  consumerCount: number;
  numSubjects: number;
  subjects: Record<string, number>;
}

export interface StreamInfo {
  config: ResolvedStreamConfig;
  state: StreamState;
  created: number;
}

export type StreamInfoView = StreamInfo & (() => StreamInfo);
export type StreamStateView = StreamState & (() => StreamState);

export interface PublishOptions {
  msgId?: string;
  messageId?: string;
  headers?: Headers;
  expectedLastSeq?: number;
  expectedLastSequence?: number;
  expectedLastSubjectSeq?: number;
  expectedLastSubjectSequence?: number;
  expectedLastMsgId?: string;
  expectedLastMessageId?: string;
  expectedStream?: string;
  expectedStreamName?: string;
  size?: number;
  timestamp?: number;
  [key: string]: unknown;
}

export interface PublishAck {
  stream: string;
  seq: number;
  duplicate: boolean;
  duplicateSeq?: number;
}

export interface StoredMessage {
  seq: number;
  subject: string;
  data: unknown;
  payload: unknown;
  headers: Headers;
  timestamp: number;
  size: number;
  msgId?: string;
}

export interface PurgeOptions {
  filter?: string;
  subject?: string;
  filterSubject?: string;
  seq?: number;
  keep?: number;
}

export interface PurgeResult {
  purged: number;
  success: boolean;
}

export interface ResolvedStreamConfig {
  name: string;
  subjects: string[];
  retention: RetentionPolicy;
  maxMsgs: number;
  maxBytes: number;
  maxAge: number;
  maxMsgsPerSubject: number;
  maxMsgSize: number;
  discard: DiscardPolicy;
  duplicateWindow: number;
  allowDirect: boolean;
  [key: string]: unknown;
}

export interface StreamConfig {
  name?: string;
  subjects?: string[];
  subject?: string | string[];
  retention?: RetentionPolicy | string;
  maxMsgs?: number;
  maxBytes?: number;
  maxAge?: number;
  maxMsgsPerSubject?: number;
  maxMsgSize?: number;
  discard?: DiscardPolicy | string;
  duplicateWindow?: number;
  storage?: string;
  allowDirect?: boolean;
  [key: string]: unknown;
}

export interface ConsumerConfig {
  name?: string;
  durableName?: string;
  durable?: string;
  filterSubject?: string;
  filterSubjects?: string[];
  ackPolicy?: AckPolicy | string;
  deliverPolicy?: DeliverPolicy | string;
  optStartSeq?: number;
  optStartSequence?: number;
  optStartTime?: number | string | Date;
  ackWait?: number;
  maxDeliver?: number;
  maxAckPending?: number;
  maxWaiting?: number;
  backoff?: number[];
  deliverSubject?: string;
  replayPolicy?: string;
  inactiveThreshold?: number;
  rateLimitBps?: number;
  headersOnly?: boolean;
  ackNone?: boolean;
  manualAck?: boolean;
  callback?: ConsumerCallback;
  [key: string]: unknown;
}

export interface ResolvedConsumerConfig {
  name: string;
  durableName?: string;
  filterSubjects: string[];
  ackPolicy: AckPolicy;
  deliverPolicy: DeliverPolicy;
  optStartSeq: number;
  optStartTime?: number;
  ackWait: number;
  maxDeliver: number;
  maxAckPending: number;
  maxWaiting: number;
  backoff: number[];
  deliverSubject?: string;
  [key: string]: unknown;
}

export interface ConsumerInfo {
  stream: string;
  name: string;
  config: ResolvedConsumerConfig;
  numAckPending: number;
  numPending: number;
  numRedelivered: number;
  delivered: number;
  ackFloor: number;
  created: number;
  active: boolean;
}

export type ConsumerInfoView = ConsumerInfo & (() => ConsumerInfo);
export type ConsumerStateView = ConsumerState & (() => ConsumerState);

export interface ConsumerState {
  numAckPending: number;
  numPending: number;
  numRedelivered: number;
  delivered: number;
  ackFloor: number;
  active: boolean;
}

export type ConsumerCallback = (message: DeliveredMessage) => void | Promise<void>;

export interface PullOptions {
  batch?: number;
  count?: number;
  expires?: number;
  timeout?: number;
  maxMessages?: number;
  noWait?: boolean;
  wait?: boolean;
}

export interface DeliveredMessage {
  stream: string;
  consumer: string;
  seq: number;
  streamSequence: number;
  subject: string;
  data: unknown;
  payload: unknown;
  headers: Headers;
  timestamp: number;
  time: Date;
  msgId?: string;
  id?: string;
  sequence: number;
  deliveryCount: number;
  redeliveryCount: number;
  redelivered: boolean;
  ack(): AckResult;
  acknowledge(): AckResult;
  nak(delay?: number): AckResult;
  ackNak(delay?: number): AckResult;
  progress(): AckResult;
  working(): AckResult;
  ackProgress(): AckResult;
  term(): AckResult;
  ackTerm(): AckResult;
  json<T = unknown>(): T;
  header(name: string): string | undefined;
}

export type Message = DeliveredMessage;
export type NatsMessage = DeliveredMessage;

export interface AckResult {
  ok: boolean;
  status: "ack" | "nak" | "progress" | "term" | "none";
  seq?: number;
  sequencer?: "explicit" | "all";
  acknowledged?: number[];
}

export interface Advisory {
  type: "max_deliveries_exceeded";
  code: "MAX_DELIVERIES_EXCEEDED";
  event: "io.nats.jetstream.advisory.v1.max_deliver";
  advisorySubject: string;
  reason: "MAX_DELIVERIES_EXCEEDED";
  stream: string;
  consumer: string;
  seq: number;
  streamSequence: number;
  stream_seq: number;
  subject: string;
  deliveries: number;
  timestamp: number;
  message: string;
}

export interface SimulateOptions {
  advance?: number;
}

export interface JetStreamEventMap {
  advisory: Advisory;
  streamCreated: StreamInfo;
  streamDeleted: string;
  consumerCreated: ConsumerInfo;
  consumerDeleted: ConsumerInfo;
  error: Error;
}

export type EventName = keyof JetStreamEventMap;
