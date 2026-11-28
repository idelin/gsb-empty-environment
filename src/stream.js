import { Clock } from "./clock.js";
import { normalizeConsumerConfig, normalizeStreamConfig, } from "./config.js";
import { JetStreamError } from "./errors.js";
import { TinyEmitter, callableView } from "./info.js";
import { filtersOverlap, subjectMatches, subjectMatchesAny, validateSubject, } from "./subjects.js";
import { RetentionPolicy, } from "./types.js";
import { Consumer } from "./consumer.js";
function byteLength(data) {
    if (typeof data === "string") {
        return new TextEncoder().encode(data).length;
    }
    if (data instanceof Uint8Array) {
        return data.byteLength;
    }
    if (data instanceof ArrayBuffer) {
        return data.byteLength;
    }
    if (ArrayBuffer.isView(data)) {
        return data.byteLength;
    }
    if (data === undefined || data === null) {
        return 0;
    }
    return new TextEncoder().encode(JSON.stringify(data)).length;
}
function normalizeHeaders(headers) {
    const normalized = {};
    if (!headers) {
        return normalized;
    }
    for (const [key, value] of Object.entries(headers)) {
        normalized[key] = String(value);
    }
    return normalized;
}
function headerValue(headers, name) {
    const wanted = name.toLowerCase();
    for (const [key, value] of Object.entries(headers)) {
        if (key.toLowerCase() === wanted) {
            return value;
        }
    }
    return undefined;
}
function optionNumber(options, ...names) {
    const normalized = new Map();
    for (const [key, value] of Object.entries(options)) {
        normalized.set(key.toLowerCase().replace(/[^a-z0-9]/g, ""), value);
    }
    for (const name of names) {
        if (Object.prototype.hasOwnProperty.call(options, name)) {
            const value = options[name];
            const number = Number(value);
            if (Number.isFinite(number)) {
                return number;
            }
        }
        const key = name.toLowerCase().replace(/[^a-z0-9]/g, "");
        if (normalized.has(key)) {
            const number = Number(normalized.get(key));
            if (Number.isFinite(number)) {
                return number;
            }
        }
    }
    return undefined;
}
function optionString(options, ...names) {
    const normalized = new Map();
    for (const [key, value] of Object.entries(options)) {
        normalized.set(key.toLowerCase().replace(/[^a-z0-9]/g, ""), value);
    }
    for (const name of names) {
        if (Object.prototype.hasOwnProperty.call(options, name)) {
            const value = options[name];
            if (value !== undefined && value !== null && value !== "") {
                return String(value);
            }
        }
        const key = name.toLowerCase().replace(/[^a-z0-9]/g, "");
        const value = normalized.get(key);
        if (value !== undefined && value !== null && value !== "") {
            return String(value);
        }
    }
    return undefined;
}
export class Stream {
    name;
    config;
    clock;
    advisories = [];
    created;
    host;
    emitter = new TinyEmitter();
    messageMap = new Map();
    subjectCounts = new Map();
    lastSubjectSeq = new Map();
    dedupe = new Map();
    consumerMap = new Map();
    nextSeqValue = 1;
    byteCountValue = 0;
    lastMsgIdValue;
    consumerId = 0;
    closed = false;
    lastPrune = 0;
    ticking = false;
    constructor(config, suppliedConfigOrHost, host) {
        const possibleHost = host ??
            (suppliedConfigOrHost &&
                typeof suppliedConfigOrHost === "object" &&
                "clock" in suppliedConfigOrHost &&
                "advisory" in suppliedConfigOrHost
                ? suppliedConfigOrHost
                : undefined);
        const suppliedConfig = possibleHost
            ? undefined
            : suppliedConfigOrHost;
        this.host = possibleHost;
        this.clock = possibleHost?.clock ?? new Clock();
        this.config = normalizeStreamConfig(config, suppliedConfig);
        this.name = this.config.name;
        this.created = this.clock.now();
    }
    get retention() {
        return this.config.retention;
    }
    get nextSeq() {
        return this.nextSeqValue;
    }
    get nextSequence() {
        return this.nextSeqValue;
    }
    get lastSeq() {
        return this.nextSeqValue - 1;
    }
    get lastSequence() {
        return this.nextSeqValue - 1;
    }
    get firstSeq() {
        let first = 0;
        for (const seq of this.messageMap.keys()) {
            if (first === 0 || seq < first) {
                first = seq;
            }
        }
        return first || this.nextSeqValue;
    }
    get firstSequence() {
        return this.firstSeq;
    }
    get messageCount() {
        this.tick();
        return this.messageMap.size;
    }
    get byteCount() {
        this.tick();
        return this.byteCountValue;
    }
    get consumers() {
        return [...this.consumerMap.values()];
    }
    get consumerCount() {
        return this.consumerMap.size;
    }
    get messages() {
        return this.getMessages();
    }
    publish(subjectOrMessage, dataOrOptions, suppliedOptions) {
        this.assertOpen();
        this.tick();
        let subject;
        let data;
        let options;
        if (typeof subjectOrMessage === "string") {
            subject = subjectOrMessage;
            data = dataOrOptions;
            options = { ...(suppliedOptions ?? {}) };
        }
        else {
            subject = String(subjectOrMessage.subject ?? "");
            data = subjectOrMessage.data;
            const second = dataOrOptions && typeof dataOrOptions === "object"
                ? dataOrOptions
                : {};
            options = { ...subjectOrMessage, ...second };
        }
        try {
            validateSubject(subject, false);
        }
        catch (error) {
            throw new JetStreamError("INVALID_SUBJECT", `invalid publish subject ${subject}: ${error.message}`);
        }
        if (!subjectMatchesAny(this.config.subjects, subject)) {
            throw new JetStreamError("SUBJECT_NOT_MATCHED", `subject ${subject} does not match stream ${this.name}`);
        }
        const expectedStream = optionString(options, "expectedStream", "expectedStreamName", "expected_stream", "expected_stream_name");
        if (expectedStream !== undefined && expectedStream !== this.name) {
            throw new JetStreamError("EXPECTED_STREAM_MISMATCH", `expected stream ${expectedStream}, but publishing to ${this.name}`);
        }
        const expectedLastSeq = optionNumber(options, "expectedLastSeq", "expectedLastSequence", "expected_last_seq", "expected_last_sequence");
        if (expectedLastSeq !== undefined && expectedLastSeq !== this.lastSeq) {
            throw new JetStreamError("EXPECTED_LAST_SEQ_MISMATCH", `expected last sequence ${expectedLastSeq}, but stream is at ${this.lastSeq}`, { expected: expectedLastSeq, actual: this.lastSeq });
        }
        const expectedSubjectSeq = optionNumber(options, "expectedLastSubjectSeq", "expectedLastSubjectSequence", "expected_last_subject_seq", "expected_last_subject_sequence");
        const actualSubjectSeq = this.lastSubjectSeq.get(subject) ?? 0;
        if (expectedSubjectSeq !== undefined &&
            expectedSubjectSeq !== actualSubjectSeq) {
            throw new JetStreamError("EXPECTED_LAST_SUBJECT_SEQ_MISMATCH", `expected last sequence ${expectedSubjectSeq} for subject ${subject}, but it is ${actualSubjectSeq}`, { expected: expectedSubjectSeq, actual: actualSubjectSeq, subject });
        }
        const expectedLastMsgId = optionString(options, "expectedLastMsgId", "expectedLastMessageId", "expected_last_msg_id", "expected_last_message_id");
        if (expectedLastMsgId !== undefined &&
            expectedLastMsgId !== this.lastMsgIdValue) {
            throw new JetStreamError("EXPECTED_LAST_MSG_ID_MISMATCH", `expected last message id ${expectedLastMsgId}, but it is ${this.lastMsgIdValue ?? "<none>"}`);
        }
        const headers = normalizeHeaders(options.headers);
        const msgId = optionString(options, "msgId", "messageId", "msg_id", "message_id") ??
            headerValue(headers, "Nats-Msg-Id");
        const now = this.clock.now();
        this.pruneDedupe(now);
        if (msgId !== undefined && this.config.duplicateWindow > 0) {
            const duplicate = this.dedupe.get(msgId);
            if (duplicate && now - duplicate.at <= this.config.duplicateWindow) {
                return {
                    stream: this.name,
                    seq: duplicate.seq,
                    duplicate: true,
                    duplicateSeq: duplicate.seq,
                };
            }
        }
        const size = Math.max(0, optionNumber(options, "size") ?? byteLength(data));
        if (this.config.maxMsgSize > 0 && size > this.config.maxMsgSize) {
            throw new JetStreamError("MESSAGE_TOO_LARGE", `message size ${size} exceeds max message size ${this.config.maxMsgSize}`);
        }
        this.makeRoom(subject, size);
        const seq = this.nextSeqValue;
        this.nextSeqValue += 1;
        const interestRequired = new Set();
        if (this.config.retention === RetentionPolicy.Interest) {
            for (const consumer of this.consumerMap.values()) {
                if (consumer.active &&
                    consumer.matchesSubject(subject)) {
                    interestRequired.add(consumer.name);
                }
            }
        }
        const message = {
            seq,
            subject,
            data,
            payload: data,
            headers,
            timestamp: optionNumber(options, "timestamp") ?? now,
            size,
            msgId,
            interestRequired,
        };
        this.messageMap.set(seq, message);
        this.byteCountValue += size;
        this.subjectCounts.set(subject, (this.subjectCounts.get(subject) ?? 0) + 1);
        this.lastSubjectSeq.set(subject, seq);
        if (msgId !== undefined) {
            this.dedupe.set(msgId, { seq, at: now });
            this.lastMsgIdValue = msgId;
        }
        if (this.config.retention === RetentionPolicy.Interest &&
            interestRequired.size === 0) {
            this.deleteStored(seq);
            return { stream: this.name, seq, duplicate: false };
        }
        this.emitter.emit("message", this.publicMessage(message));
        for (const consumer of this.consumerMap.values()) {
            consumer.notifyNewMessage(message);
        }
        return { stream: this.name, seq, duplicate: false };
    }
    publishMessage(message, options) {
        return this.publish(message, options);
    }
    append(subject, data, options) {
        return this.publish(subject, data, options);
    }
    store(message, options) {
        return this.publish(message, options);
    }
    addConsumer(config, suppliedConfig) {
        this.assertOpen();
        this.tick();
        const normalized = normalizeConsumerConfig(config, suppliedConfig);
        if (!normalized.name) {
            normalized.name = `consumer-${++this.consumerId}`;
        }
        if (this.consumerMap.has(normalized.name)) {
            throw new JetStreamError("CONSUMER_EXISTS", `consumer ${normalized.name} already exists on stream ${this.name}`);
        }
        const filters = this.effectiveConsumerFilters(normalized.filterSubjects);
        if (this.config.retention === RetentionPolicy.WorkQueue) {
            for (const existing of this.consumerMap.values()) {
                const existingFilters = this.effectiveConsumerFilters(existing.config.filterSubjects);
                if (filtersOverlap(filters, existingFilters)) {
                    throw new JetStreamError("WORKQUEUE_FILTER_OVERLAP", `WorkQueue consumer filter ${filters.join(",")} overlaps active consumer ${existing.name} filter ${existingFilters.join(",")}`, {
                        filters,
                        existingConsumer: existing.name,
                        existingFilters,
                    });
                }
            }
        }
        const consumer = new Consumer(this, normalized, this.clock);
        this.consumerMap.set(consumer.name, consumer);
        this.host?.consumerCreated(consumer.info());
        this.emitter.emit("consumerCreated", consumer.info());
        const callback = (normalized.callback ??
            normalized.cb ??
            normalized.handler ??
            normalized.onMessage);
        if (typeof callback === "function") {
            consumer.consume(callback);
        }
        return consumer;
    }
    createConsumer(config, suppliedConfig) {
        return this.addConsumer(config, suppliedConfig);
    }
    getConsumer(name) {
        return this.consumerMap.get(name);
    }
    hasConsumer(name) {
        return this.consumerMap.has(name);
    }
    consumer(name) {
        return this.getConsumer(name);
    }
    lookupConsumer(name) {
        return this.getConsumer(name);
    }
    listConsumers() {
        return this.consumers;
    }
    deleteConsumer(name) {
        const consumer = this.consumerMap.get(name);
        if (!consumer) {
            return false;
        }
        const info = consumer.info();
        this.consumerMap.delete(name);
        consumer.deleteInternal();
        this.emitter.emit("consumerDeleted", info);
        this.host?.consumerDeleted(info);
        this.releaseInterest(name);
        return true;
    }
    removeConsumer(name) {
        return this.deleteConsumer(name);
    }
    removeConsumerObject(consumer) {
        if (this.consumerMap.get(consumer.name) !== consumer) {
            return false;
        }
        return this.deleteConsumer(consumer.name);
    }
    purge(options, legacyFilter) {
        this.assertOpen();
        this.tick();
        const resolved = typeof options === "string" ? {} : (options ?? {});
        const filter = (typeof options === "string" ? options : undefined) ??
            legacyFilter ??
            resolved.filter ??
            resolved.filterSubject ??
            resolved.subject;
        if (filter !== undefined) {
            try {
                validateSubject(filter, true);
            }
            catch (error) {
                throw new JetStreamError("INVALID_SUBJECT", `invalid purge filter ${filter}: ${error.message}`);
            }
        }
        const candidates = [];
        for (const message of this.messageMap.values()) {
            if (filter === undefined || subjectMatches(filter, message.subject)) {
                candidates.push(message.seq);
            }
        }
        candidates.sort((left, right) => left - right);
        let selected = candidates;
        if (resolved.keep !== undefined && resolved.keep >= 0) {
            selected = candidates.slice(0, Math.max(0, candidates.length - resolved.keep));
        }
        if (resolved.seq !== undefined) {
            selected = selected.filter((seq) => seq <= resolved.seq);
        }
        for (const seq of selected) {
            this.deleteStored(seq);
        }
        return { purged: selected.length, success: true };
    }
    deleteMessage(seq, _noErase = false) {
        this.assertOpen();
        return this.deleteStored(seq);
    }
    getMessage(seq) {
        this.tick();
        const message = this.messageMap.get(seq);
        return message ? this.publicMessage(message) : undefined;
    }
    getMessageCount() {
        return this.messageCount;
    }
    getByteCount() {
        return this.byteCountValue;
    }
    getMessages(filter) {
        this.tick();
        let messages = [...this.messageMap.values()];
        if (filter !== undefined) {
            messages = messages.filter((message) => subjectMatches(filter, message.subject));
        }
        messages.sort((left, right) => left.seq - right.seq);
        return messages.map((message) => this.publicMessage(message));
    }
    getState() {
        this.tick();
        const subjects = {};
        for (const [subject, count] of this.subjectCounts) {
            if (count > 0) {
                subjects[subject] = count;
            }
        }
        return {
            messages: this.messageMap.size,
            bytes: this.byteCountValue,
            firstSeq: this.firstSeq,
            lastSeq: this.lastSeq,
            consumerCount: this.consumerMap.size,
            numSubjects: Object.keys(subjects).length,
            subjects,
        };
    }
    getInfo() {
        return {
            config: this.config,
            state: this.getState(),
            created: this.created,
        };
    }
    get info() {
        const snapshot = this.getInfo();
        return callableView(() => this.getInfo(), snapshot);
    }
    get state() {
        const snapshot = this.getState();
        return callableView(() => this.getState(), snapshot);
    }
    on(event, listener) {
        return this.emitter.on(event, listener);
    }
    once(event, listener) {
        return this.emitter.once(event, listener);
    }
    onAdvisory(listener) {
        return this.emitter.on("advisory", listener);
    }
    onMessage(listener) {
        return this.emitter.on("message", listener);
    }
    advanceTime(milliseconds) {
        if (this.host) {
            return this.host.advanceTime(milliseconds);
        }
        this.clock.advance(milliseconds);
        this.tick();
        return this.clock.now();
    }
    tick(now = this.clock.now()) {
        if (this.closed || this.ticking) {
            return;
        }
        this.ticking = true;
        try {
            this.pruneDedupe(now);
            if (this.config.maxAge > 0) {
                this.purgeExpired(now);
            }
            for (const consumer of this.consumerMap.values()) {
                consumer.tick(now);
            }
            this.lastPrune = now;
        }
        finally {
            this.ticking = false;
        }
    }
    nextDeadline() {
        let earliest;
        for (const consumer of this.consumerMap.values()) {
            const deadline = consumer.nextDeadline();
            if (deadline !== undefined &&
                (earliest === undefined || deadline < earliest)) {
                earliest = deadline;
            }
        }
        return earliest;
    }
    acknowledge(consumer, seq) {
        const message = this.messageMap.get(seq);
        if (!message) {
            return;
        }
        if (!this.matchesConsumerFilter(consumer, message.subject)) {
            return;
        }
        if (this.config.retention === RetentionPolicy.WorkQueue) {
            this.deleteStored(seq);
            return;
        }
        if (this.config.retention === RetentionPolicy.Interest) {
            message.interestRequired.delete(consumer.name);
            if (message.interestRequired.size === 0) {
                this.deleteStored(seq);
            }
        }
    }
    emitAdvisory(consumer, seq, subject, deliveries) {
        const advisory = {
            type: "max_deliveries_exceeded",
            code: "MAX_DELIVERIES_EXCEEDED",
            event: "io.nats.jetstream.advisory.v1.max_deliver",
            advisorySubject: `$JS.EVENT.ADVISORY.CONSUMER.MAX_DELIVERIES.${this.name}.${consumer.name}`,
            reason: "MAX_DELIVERIES_EXCEEDED",
            stream: this.name,
            consumer: consumer.name,
            seq,
            streamSequence: seq,
            stream_seq: seq,
            subject,
            deliveries,
            timestamp: this.clock.now(),
            message: `maximum deliveries exceeded for message ${seq} on ${this.name}/${consumer.name}`,
        };
        this.advisories.push(advisory);
        this.emitter.emit("advisory", advisory);
        this.host?.advisory(advisory);
        return advisory;
    }
    matchesSubject(subject) {
        return subjectMatchesAny(this.config.subjects, subject);
    }
    matchesConsumerFilter(consumer, subject) {
        const filters = consumer.config.filterSubjects;
        return filters.length === 0 || subjectMatchesAny(filters, subject);
    }
    effectiveConsumerFilters(filters) {
        if (filters.length > 0) {
            return [...filters];
        }
        return this.config.subjects.length > 0 ? [...this.config.subjects] : [">"];
    }
    getStoredMessage(seq) {
        return this.messageMap.get(seq);
    }
    getStoredMessages() {
        return [...this.messageMap.values()].sort((left, right) => left.seq - right.seq);
    }
    lastDeliverableSeq() {
        let last = 0;
        for (const seq of this.messageMap.keys()) {
            if (seq > last) {
                last = seq;
            }
        }
        return last;
    }
    notifyConsumerCreated(consumer) {
        this.host?.consumerCreated(consumer.info());
    }
    close() {
        this.closed = true;
        for (const consumer of this.consumerMap.values()) {
            consumer.deleteInternal();
        }
        this.consumerMap.clear();
        this.emitter.removeAllListeners();
    }
    makeRoom(subject, size) {
        const { maxMsgs, maxBytes, maxMsgsPerSubject, discard } = this.config;
        if (maxBytes > 0 && size > maxBytes) {
            throw new JetStreamError("MAX_BYTES_EXCEEDED", `message size ${size} exceeds max bytes ${maxBytes}`);
        }
        if (discard === "new") {
            if (maxMsgs > 0 && this.messageMap.size + 1 > maxMsgs) {
                throw new JetStreamError("MAX_MSGS_EXCEEDED", `stream ${this.name} has reached max messages ${maxMsgs}`);
            }
            if (maxBytes > 0 && this.byteCountValue + size > maxBytes) {
                throw new JetStreamError("MAX_BYTES_EXCEEDED", `stream ${this.name} has reached max bytes ${maxBytes}`);
            }
            if (maxMsgsPerSubject > 0 &&
                (this.subjectCounts.get(subject) ?? 0) + 1 > maxMsgsPerSubject) {
                throw new JetStreamError("MAX_MSGS_PER_SUBJECT_EXCEEDED", `subject ${subject} has reached max messages ${maxMsgsPerSubject}`);
            }
            return;
        }
        if (maxMsgsPerSubject > 0) {
            while ((this.subjectCounts.get(subject) ?? 0) + 1 > maxMsgsPerSubject) {
                const oldest = this.oldestSubjectMessage(subject);
                if (oldest === undefined) {
                    break;
                }
                this.deleteStored(oldest);
            }
        }
        while (maxMsgs > 0 && this.messageMap.size + 1 > maxMsgs) {
            const oldest = this.oldestMessage();
            if (oldest === undefined) {
                break;
            }
            this.deleteStored(oldest);
        }
        while (maxBytes > 0 && this.byteCountValue + size > maxBytes) {
            const oldest = this.oldestMessage();
            if (oldest === undefined) {
                break;
            }
            this.deleteStored(oldest);
        }
        if (maxBytes > 0 && this.byteCountValue + size > maxBytes) {
            throw new JetStreamError("MAX_BYTES_EXCEEDED", `message size ${size} exceeds available max bytes ${maxBytes}`);
        }
    }
    oldestMessage() {
        let oldest;
        for (const seq of this.messageMap.keys()) {
            if (oldest === undefined || seq < oldest) {
                oldest = seq;
            }
        }
        return oldest;
    }
    oldestSubjectMessage(subject) {
        let oldest;
        for (const message of this.messageMap.values()) {
            if (message.subject === subject &&
                (oldest === undefined || message.seq < oldest)) {
                oldest = message.seq;
            }
        }
        return oldest;
    }
    deleteStored(seq) {
        const message = this.messageMap.get(seq);
        if (!message) {
            return false;
        }
        this.messageMap.delete(seq);
        this.byteCountValue = Math.max(0, this.byteCountValue - message.size);
        const subjectCount = (this.subjectCounts.get(message.subject) ?? 1) - 1;
        if (subjectCount <= 0) {
            this.subjectCounts.delete(message.subject);
        }
        else {
            this.subjectCounts.set(message.subject, subjectCount);
        }
        for (const consumer of this.consumerMap.values()) {
            consumer.messageRemoved(seq);
        }
        return true;
    }
    purgeExpired(now) {
        const expired = [];
        for (const message of this.messageMap.values()) {
            if (message.timestamp + this.config.maxAge <= now) {
                expired.push(message.seq);
            }
        }
        for (const seq of expired) {
            this.deleteStored(seq);
        }
    }
    pruneDedupe(now) {
        if (this.config.duplicateWindow <= 0) {
            this.dedupe.clear();
            return;
        }
        if (now - this.lastPrune < 1_000) {
            return;
        }
        for (const [id, entry] of this.dedupe) {
            if (now - entry.at > this.config.duplicateWindow) {
                this.dedupe.delete(id);
            }
        }
    }
    releaseInterest(name) {
        if (this.config.retention !== RetentionPolicy.Interest) {
            return;
        }
        const removals = [];
        for (const message of this.messageMap.values()) {
            message.interestRequired.delete(name);
            if (message.interestRequired.size === 0) {
                removals.push(message.seq);
            }
        }
        for (const seq of removals) {
            this.deleteStored(seq);
        }
    }
    publicMessage(message) {
        return {
            seq: message.seq,
            subject: message.subject,
            data: message.data,
            payload: message.data,
            headers: { ...message.headers },
            timestamp: message.timestamp,
            size: message.size,
            msgId: message.msgId,
        };
    }
    assertOpen() {
        if (this.closed) {
            throw new JetStreamError("STREAM_NOT_FOUND", `stream ${this.name} is closed`, undefined, 404);
        }
    }
}
export { byteLength, headerValue };
