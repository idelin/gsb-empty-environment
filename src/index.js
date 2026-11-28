export { JetStream, JetStream as JetStreamEngine, JetStream as JetStreamContext, JetStream as JetStreamStore, JetStream as StreamStore, JetStream as NatsJetStream, JetStream as JetStreamManager, } from "./engine.js";
export { Stream, Stream as JetStreamStream } from "./stream.js";
export { Consumer, Consumer as DurableConsumer, Consumer as JetStreamConsumer, Consumer as ConsumerStateMachine, } from "./consumer.js";
export { AckAll, AckAllPolicy, AckExplicit, AckExplicitPolicy, AckNone, AckNonePolicy, AckPolicy, DeliverAll, DeliverByStartSeq, DeliverByStartSequence, DeliverLast, DeliverLastPerSubject, DeliverNew, DeliverPolicy, DiscardNew, DiscardNewPolicy, DiscardOld, DiscardOldPolicy, DiscardPolicy, Interest, InterestPolicy, Limits, LimitsPolicy, RetentionPolicy, WorkQueue, WorkQueuePolicy, } from "./types.js";
export { ErrorCode, JetStreamApiError, JetStreamError, } from "./errors.js";
export { filtersOverlap, isValidSubject, isValidSubjectPattern, matchesSubject, subjectMatches, subjectMatchesAny, subjectsOverlap, } from "./subjects.js";
export { matchesSubject as matchSubject, matchesSubject as matchSubjectPattern, subjectMatches as subjectMatchesPattern, subjectsOverlap as subjectPatternsOverlap, filtersOverlap as subjectFiltersOverlap, } from "./subjects.js";
export { normalizeAckPolicy, normalizeConsumerConfig, normalizeDeliverPolicy, normalizeStreamConfig, } from "./config.js";
import { JetStream } from "./engine.js";
export function createJetStream() {
    return new JetStream();
}
export function createJetStreamEngine() {
    return new JetStream();
}
export function createJetStreamContext() {
    return new JetStream();
}
export const createStore = createJetStreamEngine;
export function createStream(config, suppliedConfig) {
    return new JetStream().addStream(config, suppliedConfig);
}
export function createConsumer(stream, config, suppliedConfig) {
    return stream.addConsumer(config, suppliedConfig);
}
export const NatsMsgIdHeader = "Nats-Msg-Id";
export const NATS_MSG_ID_HEADER = "Nats-Msg-Id";
export default JetStream;
