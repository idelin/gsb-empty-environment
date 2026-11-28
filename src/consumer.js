import { normalizeConsumerConfig } from "./config.js";
import { JetStreamError } from "./errors.js";
import { TinyEmitter, callableView } from "./info.js";
import { subjectMatchesAny } from "./subjects.js";
import { AckPolicy, DeliverPolicy, } from "./types.js";
function isObject(value) {
    return typeof value === "object" && value !== null;
}
function unrefTimer(timer) {
    const candidate = timer;
    candidate.unref?.();
}
function refTimer(timer) {
    const candidate = timer;
    candidate.ref?.();
}
function messageSequence(value) {
    if (typeof value === "number" && Number.isInteger(value) && value > 0) {
        return value;
    }
    if (typeof value === "string" && /^\d+$/.test(value)) {
        return Number(value);
    }
    if (isObject(value)) {
        for (const key of [
            "seq",
            "streamSequence",
            "stream_seq",
            "sequence",
            "deliverySeq",
        ]) {
            const candidate = value[key];
            if (typeof candidate === "number" &&
                Number.isInteger(candidate) &&
                candidate > 0) {
                return candidate;
            }
        }
        if (isObject(value.message)) {
            return messageSequence(value.message);
        }
    }
    return undefined;
}
function parsePullArguments(first, second) {
    let batch = 1;
    let expires;
    let noWait = false;
    const options = isObject(first) ? first : isObject(second) ? second : {};
    if (typeof first === "number") {
        batch = first;
    }
    else if (isObject(first)) {
        const raw = first;
        batch = Number(raw.batch ??
            raw.count ??
            raw.maxMessages ??
            raw.max_messages ??
            raw.batch_size ??
            1);
    }
    if (typeof second === "number") {
        expires = second;
    }
    const optionExpires = options.expires ??
        options.timeout ??
        options.expires_at;
    if (optionExpires !== undefined) {
        expires = Number(optionExpires);
    }
    noWait =
        Boolean(options.no_wait) ||
            Boolean(options.noWait) ||
            options.wait === false;
    if (options.wait === true && expires === undefined) {
        expires = 30_000;
    }
    if (!Number.isFinite(batch) || batch <= 0) {
        throw new JetStreamError("INVALID_CONFIG", "pull batch must be a positive number");
    }
    batch = Math.floor(batch);
    if (expires !== undefined && (!Number.isFinite(expires) || expires < 0)) {
        throw new JetStreamError("INVALID_CONFIG", "pull expiration must be a non-negative number");
    }
    return { batch, expires, noWait };
}
export class Consumer {
    stream;
    config;
    clock;
    name;
    created;
    advisories = [];
    active = true;
    paused = false;
    emitter = new TinyEmitter();
    inFlight = new Map();
    deliveries = new Map();
    acknowledged = new Set();
    terminated = new Set();
    retry = new Map();
    eligible = [];
    eligibleSet = new Set();
    waiters = [];
    timers = new Map();
    cursor = 1;
    handler;
    dispatching = false;
    closed = false;
    deliveredCount = 0;
    redeliveredCount = 0;
    ackFloorValue = 0;
    constructor(stream, config, clock = stream.clock) {
        const resolved = normalizeConsumerConfig(config);
        if (!resolved.name) {
            resolved.name = `consumer-${Date.now().toString(36)}`;
        }
        this.stream = stream;
        this.config = resolved;
        this.clock = clock;
        this.name = resolved.name;
        this.created = clock.now();
        this.initializeDeliveryPosition();
    }
    get maxAckPending() {
        return this.config.maxAckPending;
    }
    get durableName() {
        return this.config.durableName ?? this.name;
    }
    get filterSubject() {
        return this.config.filterSubjects[0];
    }
    get filterSubjects() {
        return [...this.config.filterSubjects];
    }
    get ackPolicy() {
        return this.config.ackPolicy;
    }
    get deliverPolicy() {
        return this.config.deliverPolicy;
    }
    get numAckPending() {
        return this.inFlight.size;
    }
    get ackPending() {
        return this.inFlight.size;
    }
    get numRedelivered() {
        return this.redeliveredCount;
    }
    get delivered() {
        return this.deliveredCount;
    }
    get waiting() {
        return this.waiters.filter((waiter) => !waiter.settled).length;
    }
    get numWaiting() {
        return this.waiting;
    }
    get numPending() {
        return this.computePending();
    }
    get pending() {
        return this.computePending();
    }
    get ackFloor() {
        return this.ackFloorValue;
    }
    get deliveryCount() {
        return this.deliveredCount;
    }
    matchesSubject(subject) {
        return (this.config.filterSubjects.length === 0 ||
            subjectMatchesAny(this.config.filterSubjects, subject));
    }
    pull(first, second) {
        this.assertOpen();
        const { batch, expires, noWait } = parsePullArguments(first, second);
        const now = this.clock.now();
        this.stream.tick(now);
        const messages = this.takeDeliveries(batch, now);
        const result = messages;
        let resolvePromise;
        let rejectPromise;
        let waiterReference;
        const promise = new Promise((resolve, reject) => {
            resolvePromise = resolve;
            rejectPromise = reject;
        });
        const then = (onFulfilled, onRejected) => {
            if (waiterReference?.timer !== undefined) {
                refTimer(waiterReference.timer);
            }
            return promise.then(onFulfilled, onRejected);
        };
        const catchMethod = (onRejected) => {
            if (waiterReference?.timer !== undefined) {
                refTimer(waiterReference.timer);
            }
            return promise.catch(onRejected);
        };
        const finallyMethod = (onFinally) => {
            if (waiterReference?.timer !== undefined) {
                refTimer(waiterReference.timer);
            }
            return promise.finally(onFinally);
        };
        Object.defineProperties(result, {
            then: { value: then, enumerable: false },
            catch: { value: catchMethod, enumerable: false },
            finally: { value: finallyMethod, enumerable: false },
        });
        if (result.length >= batch ||
            noWait ||
            expires === undefined ||
            expires <= 0) {
            resolvePromise([...result]);
            return result;
        }
        waiterReference = this.addWaiter({
            messages: result,
            batch,
            resolve: resolvePromise,
            reject: rejectPromise,
            deadline: now + expires,
            settled: false,
        });
        return result;
    }
    pullBatch(first, second) {
        return this.pull(first, second);
    }
    fetch(first, second) {
        this.assertOpen();
        const { batch, expires, noWait } = parsePullArguments(first, second);
        const now = this.clock.now();
        this.stream.tick(now);
        const messages = this.takeDeliveries(batch, now);
        if (messages.length >= batch ||
            noWait ||
            expires === undefined ||
            expires <= 0) {
            return Promise.resolve(messages);
        }
        return new Promise((resolve, reject) => {
            this.addWaiter({
                messages,
                batch,
                resolve,
                reject,
                deadline: now + expires,
                settled: false,
            }, true);
        });
    }
    pullAsync(first, second) {
        return this.fetch(first, second);
    }
    async next(timeout = 30_000) {
        const messages = await this.fetch(1, timeout);
        return messages[0];
    }
    pullOne(timeout) {
        return this.pull(1, timeout);
    }
    pullMessages(first, second) {
        return this.pull(first, second);
    }
    consume(callbackOrOptions) {
        this.assertOpen();
        const callback = typeof callbackOrOptions === "function"
            ? callbackOrOptions
            : callbackOrOptions.callback ??
                callbackOrOptions.handler ??
                callbackOrOptions.cb;
        if (!callback) {
            throw new JetStreamError("INVALID_CONFIG", "a push consumer requires a message callback");
        }
        this.handler = callback;
        const unsubscribe = (() => {
            if (this.handler === callback) {
                this.handler = undefined;
            }
        });
        unsubscribe.unsubscribe = unsubscribe;
        unsubscribe.close = unsubscribe;
        this.dispatchPush();
        return unsubscribe;
    }
    subscribe(callback) {
        return this.consume(callback);
    }
    onMessage(callback) {
        return this.consume(callback);
    }
    push(callback) {
        return this.consume(callback);
    }
    ack(value, options) {
        return this.acknowledge(value, options);
    }
    acknowledge(value, _options) {
        this.assertOpen();
        const seq = value === undefined ? this.highestInFlight() : messageSequence(value);
        if (seq === undefined) {
            return { ok: false, status: "none" };
        }
        if (this.config.ackPolicy === AckPolicy.None) {
            return { ok: false, status: "none", seq };
        }
        if (this.config.ackPolicy === AckPolicy.All) {
            return this.acknowledgeSequences([...this.inFlight.keys()].filter((candidate) => candidate <= seq), "all", seq);
        }
        return this.acknowledgeSequences([seq], "explicit", seq);
    }
    nak(value, delayOrOptions = 0) {
        this.assertOpen();
        const seq = messageSequence(value);
        if (seq === undefined) {
            return { ok: false, status: "none" };
        }
        const delay = isObject(delayOrOptions)
            ? Number(delayOrOptions.delay ?? 0)
            : Number(delayOrOptions);
        if (!Number.isFinite(delay) || delay < 0) {
            throw new JetStreamError("INVALID_CONFIG", "NAK delay must be a non-negative number");
        }
        const flight = this.inFlight.get(seq);
        if (flight) {
            this.clearTimer(`flight:${seq}`);
            this.inFlight.delete(seq);
        }
        if (this.acknowledged.has(seq)) {
            this.retry.delete(seq);
            this.removeEligible(seq);
            this.clearTimer(`retry:${seq}`);
            return { ok: false, status: "nak", seq };
        }
        if (!this.stream.getStoredMessage(seq)) {
            return { ok: false, status: "nak", seq };
        }
        const count = this.deliveries.get(seq) ?? 0;
        if (this.atMaxDeliver(count)) {
            this.emitMaxDeliver(seq, count);
            this.dispatchPush();
            this.drainWaiters();
            return { ok: true, status: "term", seq };
        }
        this.removeEligible(seq);
        if (delay <= 0) {
            this.retry.delete(seq);
            this.clearTimer(`retry:${seq}`);
            this.addEligible(seq);
        }
        else {
            this.retry.set(seq, {
                seq,
                dueAt: this.clock.now() + delay,
            });
            this.scheduleRetry(seq);
        }
        this.dispatchPush();
        this.drainWaiters();
        return { ok: true, status: "nak", seq };
    }
    ackNak(value, delayOrOptions = 0) {
        return this.nak(value, delayOrOptions);
    }
    ackMessage(value) {
        return this.ack(value);
    }
    progress(value) {
        this.assertOpen();
        const seq = messageSequence(value);
        if (seq === undefined) {
            return { ok: false, status: "none" };
        }
        const flight = this.inFlight.get(seq);
        if (!flight) {
            return { ok: false, status: "progress", seq };
        }
        const now = this.clock.now();
        flight.deadline = now + flight.delay;
        this.scheduleFlight(flight);
        return { ok: true, status: "progress", seq };
    }
    working(value) {
        return this.progress(value);
    }
    ackProgress(value) {
        return this.progress(value);
    }
    term(value) {
        this.assertOpen();
        const seq = messageSequence(value);
        if (seq === undefined) {
            return { ok: false, status: "none" };
        }
        return this.terminateSequence(seq);
    }
    ackTerm(value) {
        return this.term(value);
    }
    termMessage(value) {
        return this.term(value);
    }
    pause() {
        this.paused = true;
    }
    resume() {
        this.paused = false;
        this.dispatchPush();
        this.drainWaiters();
    }
    delete() {
        return this.stream.removeConsumerObject(this);
    }
    close() {
        return this.delete();
    }
    getInfo() {
        return {
            stream: this.stream.name,
            name: this.name,
            config: this.config,
            numAckPending: this.inFlight.size,
            numPending: this.computePending(),
            numRedelivered: this.redeliveredCount,
            delivered: this.deliveredCount,
            ackFloor: this.ackFloorValue,
            created: this.created,
            active: this.active && !this.closed,
        };
    }
    get info() {
        const snapshot = {
            stream: this.stream.name,
            name: this.name,
            config: this.config,
            numAckPending: this.inFlight.size,
            numPending: this.computePending(),
            numRedelivered: this.redeliveredCount,
            delivered: this.deliveredCount,
            ackFloor: this.ackFloorValue,
            created: this.created,
            active: this.active && !this.closed,
        };
        return callableView(() => this.getInfo(), snapshot);
    }
    get state() {
        const snapshot = this.stateSnapshot();
        return callableView(() => this.stateSnapshot(), snapshot);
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
    onError(listener) {
        return this.emitter.on("error", listener);
    }
    notifyNewMessage(message) {
        if (this.closed || !this.matchesSubject(message.subject)) {
            return;
        }
        this.scan();
        this.dispatchPush();
        this.drainWaiters();
    }
    messageRemoved(seq) {
        this.clearTimer(`flight:${seq}`);
        this.clearTimer(`retry:${seq}`);
        this.inFlight.delete(seq);
        this.retry.delete(seq);
        this.removeEligible(seq);
    }
    tick(now = this.clock.now()) {
        if (this.closed) {
            return;
        }
        const timedOut = [];
        for (const flight of this.inFlight.values()) {
            if (flight.deadline <= now) {
                timedOut.push(flight.seq);
            }
        }
        for (const seq of timedOut) {
            const flight = this.inFlight.get(seq);
            if (!flight || flight.deadline > now) {
                continue;
            }
            this.clearTimer(`flight:${seq}`);
            this.inFlight.delete(seq);
            if (!this.stream.getStoredMessage(seq) || this.acknowledged.has(seq)) {
                continue;
            }
            if (this.atMaxDeliver(flight.deliveryCount)) {
                this.emitMaxDeliver(seq, flight.deliveryCount);
            }
            else {
                this.retry.set(seq, { seq, dueAt: now });
                this.scheduleRetry(seq);
            }
        }
        for (const entry of [...this.retry.values()]) {
            if (entry.dueAt <= now) {
                this.clearTimer(`retry:${entry.seq}`);
                this.retry.delete(entry.seq);
                if (!this.acknowledged.has(entry.seq) &&
                    this.stream.getStoredMessage(entry.seq) &&
                    !this.inFlight.has(entry.seq)) {
                    this.addEligible(entry.seq);
                }
            }
        }
        for (const waiter of [...this.waiters]) {
            if (!waiter.settled &&
                waiter.deadline !== undefined &&
                waiter.deadline <= now) {
                this.settleWaiter(waiter);
            }
        }
        if (this.handler) {
            this.dispatchPush();
        }
    }
    nextDeadline() {
        let earliest;
        for (const flight of this.inFlight.values()) {
            if (earliest === undefined || flight.deadline < earliest) {
                earliest = flight.deadline;
            }
        }
        for (const entry of this.retry.values()) {
            if (earliest === undefined || entry.dueAt < earliest) {
                earliest = entry.dueAt;
            }
        }
        for (const waiter of this.waiters) {
            if (!waiter.settled &&
                waiter.deadline !== undefined &&
                (earliest === undefined || waiter.deadline < earliest)) {
                earliest = waiter.deadline;
            }
        }
        return earliest;
    }
    advanceTime(milliseconds) {
        this.stream.advanceTime(milliseconds);
        return this.clock.now();
    }
    deleteInternal() {
        if (this.closed) {
            return;
        }
        this.closed = true;
        this.active = false;
        this.handler = undefined;
        for (const timer of this.timers.values()) {
            clearTimeout(timer);
        }
        this.timers.clear();
        this.inFlight.clear();
        this.retry.clear();
        this.eligible.length = 0;
        this.eligibleSet.clear();
        for (const waiter of [...this.waiters]) {
            this.settleWaiter(waiter, true);
        }
        this.emitter.removeAllListeners();
    }
    initializeDeliveryPosition() {
        const now = this.clock.now();
        const matching = this.stream
            .getStoredMessages()
            .filter((message) => this.matchesSubject(message.subject));
        switch (this.config.deliverPolicy) {
            case DeliverPolicy.New:
                this.cursor = this.stream.nextSeq;
                break;
            case DeliverPolicy.Last: {
                const last = matching.at(-1);
                if (last) {
                    this.addEligible(last.seq);
                }
                this.cursor = this.stream.nextSeq;
                break;
            }
            case DeliverPolicy.LastPerSubject: {
                const perSubject = new Map();
                for (const message of matching) {
                    perSubject.set(message.subject, message.seq);
                }
                for (const seq of [...perSubject.values()].sort((a, b) => a - b)) {
                    this.addEligible(seq);
                }
                this.cursor = this.stream.nextSeq;
                break;
            }
            case DeliverPolicy.ByStartTime: {
                const start = this.config.optStartTime ?? now;
                const first = matching.find((message) => message.timestamp >= start);
                this.cursor = first?.seq ?? this.stream.nextSeq;
                break;
            }
            case DeliverPolicy.ByStartSequence:
                this.cursor = Math.max(1, this.config.optStartSeq || 1);
                break;
            case DeliverPolicy.All:
            default:
                this.cursor = 1;
                break;
        }
        this.scan();
    }
    scan() {
        const limit = this.stream.nextSeq;
        while (this.cursor < limit) {
            const seq = this.cursor;
            this.cursor += 1;
            if (this.acknowledged.has(seq) ||
                this.terminated.has(seq) ||
                this.inFlight.has(seq) ||
                this.retry.has(seq) ||
                this.eligibleSet.has(seq)) {
                continue;
            }
            const message = this.stream.getStoredMessage(seq);
            if (message && this.matchesSubject(message.subject)) {
                this.addEligible(seq);
            }
        }
    }
    takeDeliveries(limit, now) {
        this.scan();
        const results = [];
        let remaining = Math.min(Math.floor(limit), Math.max(0, this.config.maxAckPending - this.inFlight.size));
        this.eligible.sort((left, right) => left - right);
        while (remaining > 0 && this.eligible.length > 0) {
            const seq = this.eligible.shift();
            this.eligibleSet.delete(seq);
            if (this.acknowledged.has(seq) ||
                this.terminated.has(seq) ||
                this.inFlight.has(seq)) {
                continue;
            }
            const message = this.stream.getStoredMessage(seq);
            if (!message || !this.matchesSubject(message.subject)) {
                continue;
            }
            const delivery = this.deliver(message, now);
            if (delivery) {
                results.push(delivery);
                remaining -= 1;
            }
        }
        return results;
    }
    deliver(message, now) {
        const seq = message.seq;
        const deliveryCount = (this.deliveries.get(seq) ?? 0) + 1;
        if (this.atMaxDeliver(deliveryCount - 1)) {
            this.emitMaxDeliver(seq, deliveryCount - 1);
            return undefined;
        }
        this.deliveries.set(seq, deliveryCount);
        this.deliveredCount += 1;
        const redelivered = deliveryCount > 1;
        if (redelivered) {
            this.redeliveredCount += 1;
        }
        if (this.config.ackPolicy !== AckPolicy.None) {
            const delay = this.delayFor(deliveryCount);
            const flight = {
                seq,
                deliveryCount,
                deadline: now + delay,
                delay,
            };
            this.inFlight.set(seq, flight);
            this.scheduleFlight(flight);
        }
        else {
            this.acknowledged.add(seq);
            this.stream.acknowledge(this, seq);
        }
        const delivered = this.createDeliveredMessage(message, deliveryCount, redelivered);
        this.emitter.emit("message", delivered);
        return delivered;
    }
    createDeliveredMessage(message, deliveryCount, redelivered) {
        const headers = { ...message.headers };
        const seq = message.seq;
        const delivered = {
            stream: this.stream.name,
            consumer: this.name,
            seq,
            streamSequence: seq,
            subject: message.subject,
            data: message.data,
            payload: message.data,
            headers,
            timestamp: message.timestamp,
            time: new Date(message.timestamp),
            msgId: message.msgId,
            id: message.msgId,
            sequence: seq,
            deliveryCount,
            redeliveryCount: deliveryCount - 1,
            redelivered,
            ack: () => this.ack(seq),
            acknowledge: () => this.ack(seq),
            nak: (delay) => this.nak(seq, delay),
            ackNak: (delay) => this.nak(seq, delay),
            progress: () => this.progress(seq),
            working: () => this.progress(seq),
            ackProgress: () => this.progress(seq),
            term: () => this.term(seq),
            ackTerm: () => this.term(seq),
            json: () => {
                if (typeof message.data === "string") {
                    return JSON.parse(message.data);
                }
                if (message.data instanceof Uint8Array) {
                    return JSON.parse(new TextDecoder().decode(message.data));
                }
                return message.data;
            },
            header: (name) => {
                const wanted = name.toLowerCase();
                for (const [key, value] of Object.entries(headers)) {
                    if (key.toLowerCase() === wanted) {
                        return value;
                    }
                }
                return undefined;
            },
        };
        return delivered;
    }
    acknowledgeSequences(sequences, sequencer, requestedSeq) {
        const unique = [...new Set(sequences)].sort((left, right) => left - right);
        if (unique.length === 0) {
            unique.push(requestedSeq);
        }
        for (const seq of unique) {
            this.clearTimer(`flight:${seq}`);
            this.clearTimer(`retry:${seq}`);
            this.inFlight.delete(seq);
            this.retry.delete(seq);
            this.removeEligible(seq);
            this.acknowledged.add(seq);
            this.ackFloorValue = Math.max(this.ackFloorValue, seq);
            this.stream.acknowledge(this, seq);
        }
        this.dispatchPush();
        this.drainWaiters();
        return {
            ok: true,
            status: "ack",
            seq: requestedSeq,
            sequencer,
            acknowledged: unique,
        };
    }
    terminateSequence(seq) {
        this.clearTimer(`flight:${seq}`);
        this.clearTimer(`retry:${seq}`);
        this.inFlight.delete(seq);
        this.retry.delete(seq);
        this.removeEligible(seq);
        this.acknowledged.add(seq);
        this.terminated.add(seq);
        this.ackFloorValue = Math.max(this.ackFloorValue, seq);
        this.stream.acknowledge(this, seq);
        this.dispatchPush();
        this.drainWaiters();
        return { ok: true, status: "term", seq };
    }
    delayFor(deliveryCount) {
        if (this.config.backoff.length === 0) {
            return this.config.ackWait;
        }
        const index = Math.min(Math.max(0, deliveryCount - 1), this.config.backoff.length - 1);
        return this.config.backoff[index];
    }
    atMaxDeliver(deliveryCount) {
        return (this.config.maxDeliver > 0 &&
            deliveryCount >= this.config.maxDeliver);
    }
    emitMaxDeliver(seq, deliveryCount) {
        const message = this.stream.getStoredMessage(seq);
        if (!message) {
            return;
        }
        const advisory = this.stream.emitAdvisory(this, seq, message.subject, deliveryCount);
        this.advisories.push(advisory);
        this.emitter.emit("advisory", advisory);
    }
    scheduleFlight(flight) {
        const key = `flight:${flight.seq}`;
        this.clearTimer(key);
        const delay = Math.max(0, flight.deadline - this.clock.now());
        const timer = setTimeout(() => {
            this.timers.delete(key);
            this.stream.tick(this.clock.now());
        }, delay);
        unrefTimer(timer);
        this.timers.set(key, timer);
    }
    scheduleRetry(seq) {
        const entry = this.retry.get(seq);
        if (!entry) {
            return;
        }
        const key = `retry:${seq}`;
        this.clearTimer(key);
        const timer = setTimeout(() => {
            this.timers.delete(key);
            this.stream.tick(this.clock.now());
        }, Math.max(0, entry.dueAt - this.clock.now()));
        unrefTimer(timer);
        this.timers.set(key, timer);
    }
    clearTimer(key) {
        const timer = this.timers.get(key);
        if (timer !== undefined) {
            clearTimeout(timer);
            this.timers.delete(key);
        }
    }
    addEligible(seq) {
        if (this.eligibleSet.has(seq)) {
            return;
        }
        this.eligibleSet.add(seq);
        this.eligible.push(seq);
        this.eligible.sort((left, right) => left - right);
    }
    removeEligible(seq) {
        if (!this.eligibleSet.has(seq)) {
            return;
        }
        this.eligibleSet.delete(seq);
        const index = this.eligible.indexOf(seq);
        if (index >= 0) {
            this.eligible.splice(index, 1);
        }
    }
    dispatchPush() {
        if (this.dispatching ||
            !this.handler ||
            this.paused ||
            this.closed) {
            return;
        }
        this.dispatching = true;
        try {
            let keepDispatching = true;
            while (keepDispatching && !this.paused && !this.closed) {
                if (!this.handler) {
                    break;
                }
                const deliveries = this.takeDeliveries(Math.max(0, this.config.maxAckPending - this.inFlight.size), this.clock.now());
                keepDispatching = deliveries.length > 0;
                for (const delivery of deliveries) {
                    const handler = this.handler;
                    if (!handler || this.paused) {
                        break;
                    }
                    try {
                        const result = handler(delivery);
                        if (result && typeof result.then === "function") {
                            result.catch((error) => {
                                this.emitter.emit("error", error instanceof Error ? error : new Error(String(error)));
                            });
                        }
                    }
                    catch (error) {
                        this.emitter.emit("error", error instanceof Error ? error : new Error(String(error)));
                    }
                }
            }
        }
        finally {
            this.dispatching = false;
        }
    }
    addWaiter(waiter, keepAlive = false) {
        if (this.config.maxWaiting > 0 &&
            this.waiters.filter((entry) => !entry.settled).length >=
                this.config.maxWaiting) {
            throw new JetStreamError("MAX_WAITING_EXCEEDED", `consumer ${this.name} has reached max waiting ${this.config.maxWaiting}`);
        }
        if (waiter.deadline !== undefined) {
            waiter.timer = setTimeout(() => {
                this.settleWaiter(waiter);
            }, Math.max(0, waiter.deadline - this.clock.now()));
            if (!keepAlive) {
                unrefTimer(waiter.timer);
            }
        }
        this.waiters.push(waiter);
        this.drainWaiters();
        return waiter;
    }
    drainWaiters() {
        if (this.closed) {
            return;
        }
        const now = this.clock.now();
        for (const waiter of this.waiters) {
            if (waiter.settled) {
                continue;
            }
            const needed = Math.max(0, waiter.batch - waiter.messages.length);
            if (needed > 0) {
                const deliveries = this.takeDeliveries(needed, now);
                waiter.messages.push(...deliveries);
            }
            if (waiter.messages.length >= waiter.batch ||
                (waiter.deadline !== undefined && now >= waiter.deadline)) {
                this.settleWaiter(waiter);
            }
        }
        this.waiters.splice(0, this.waiters.length, ...this.waiters.filter((waiter) => !waiter.settled));
    }
    settleWaiter(waiter, reject = false) {
        if (waiter.settled) {
            return;
        }
        waiter.settled = true;
        if (waiter.timer !== undefined) {
            clearTimeout(waiter.timer);
        }
        if (reject) {
            waiter.reject(new JetStreamError("CONSUMER_NOT_FOUND", `consumer ${this.name} is closed`, undefined, 404));
        }
        else {
            waiter.resolve([...waiter.messages]);
        }
    }
    computePending() {
        if (this.closed) {
            return 0;
        }
        const pending = new Set(this.eligible);
        for (const seq of this.retry.keys()) {
            pending.add(seq);
        }
        for (const message of this.stream.getStoredMessages()) {
            if (message.seq >= this.cursor &&
                this.matchesSubject(message.subject) &&
                !this.acknowledged.has(message.seq) &&
                !this.terminated.has(message.seq) &&
                !this.inFlight.has(message.seq)) {
                pending.add(message.seq);
            }
        }
        return pending.size;
    }
    stateSnapshot() {
        return {
            numAckPending: this.inFlight.size,
            numPending: this.computePending(),
            numRedelivered: this.redeliveredCount,
            delivered: this.deliveredCount,
            ackFloor: this.ackFloorValue,
            active: this.active && !this.closed,
        };
    }
    highestInFlight() {
        let highest;
        for (const seq of this.inFlight.keys()) {
            if (highest === undefined || seq > highest) {
                highest = seq;
            }
        }
        return highest;
    }
    assertOpen() {
        if (this.closed || !this.active) {
            throw new JetStreamError("CONSUMER_NOT_FOUND", `consumer ${this.name} is closed`, undefined, 404);
        }
    }
}
