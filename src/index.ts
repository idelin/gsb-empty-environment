export {
  JetStream,
  JetStream as JetStreamEngine,
  JetStream as JetStreamContext,
  JetStream as JetStreamStore,
  JetStream as StreamStore,
  JetStream as NatsJetStream,
  JetStream as JetStreamManager,
} from "./engine.js";
export { Stream, Stream as JetStreamStream } from "./stream.js";
export {
  Consumer,
  Consumer as DurableConsumer,
  Consumer as JetStreamConsumer,
  Consumer as ConsumerStateMachine,
} from "./consumer.js";
export type { PullBatch, PushSubscription } from "./consumer.js";

export {
  AckAll,
  AckAllPolicy,
  AckExplicit,
  AckExplicitPolicy,
  AckNone,
  AckNonePolicy,
  AckPolicy,
  DeliverAll,
  DeliverByStartSeq,
  DeliverByStartSequence,
  DeliverLast,
  DeliverLastPerSubject,
  DeliverNew,
  DeliverPolicy,
  DiscardNew,
  DiscardNewPolicy,
  DiscardOld,
  DiscardOldPolicy,
  DiscardPolicy,
  Interest,
  InterestPolicy,
  Limits,
  LimitsPolicy,
  RetentionPolicy,
  WorkQueue,
  WorkQueuePolicy,
} from "./types.js";
export type {
  AckResult,
  Advisory,
  ConsumerCallback,
  ConsumerConfig,
  ConsumerInfo,
  ConsumerInfoView,
  ConsumerState,
  ConsumerStateView,
  DeliveredMessage,
  Headers,
  JetStreamEventMap,
  Message,
  NatsMessage,
  PublishAck,
  PublishOptions,
  PullOptions,
  PurgeOptions,
  PurgeResult,
  ResolvedConsumerConfig,
  ResolvedStreamConfig,
  SimulateOptions,
  StoredMessage,
  StreamConfig,
  StreamInfo,
  StreamInfoView,
  StreamState,
  StreamStateView,
} from "./types.js";

export {
  ErrorCode,
  JetStreamApiError,
  JetStreamError,
  type JetStreamErrorCode,
} from "./errors.js";
export {
  filtersOverlap,
  isValidSubject,
  isValidSubjectPattern,
  matchesSubject,
  subjectMatches,
  subjectMatchesAny,
  subjectsOverlap,
} from "./subjects.js";
export {
  matchesSubject as matchSubject,
  matchesSubject as matchSubjectPattern,
  subjectMatches as subjectMatchesPattern,
  subjectsOverlap as subjectPatternsOverlap,
  filtersOverlap as subjectFiltersOverlap,
} from "./subjects.js";
export {
  normalizeAckPolicy,
  normalizeConsumerConfig,
  normalizeDeliverPolicy,
  normalizeStreamConfig,
} from "./config.js";

import { JetStream } from "./engine.js";
import { Stream } from "./stream.js";
import type { ConsumerConfig, StreamConfig } from "./types.js";
import type { Consumer } from "./consumer.js";

export function createJetStream(): JetStream {
  return new JetStream();
}

export function createJetStreamEngine(): JetStream {
  return new JetStream();
}

export function createJetStreamContext(): JetStream {
  return new JetStream();
}

export const createStore = createJetStreamEngine;

export function createStream(
  config: StreamConfig | string,
  suppliedConfig?: StreamConfig,
): Stream {
  return new JetStream().addStream(config, suppliedConfig);
}

export function createConsumer(
  stream: Stream,
  config: ConsumerConfig | string,
  suppliedConfig?: ConsumerConfig,
): Consumer {
  return stream.addConsumer(config, suppliedConfig);
}

export const NatsMsgIdHeader = "Nats-Msg-Id";
export const NATS_MSG_ID_HEADER = "Nats-Msg-Id";

export default JetStream;
