import { Clock } from "./clock.js";
import { JetStreamError } from "./errors.js";
import { TinyEmitter } from "./info.js";
import { Stream } from "./stream.js";
export class JetStream {
    clock = new Clock();
    advisories = [];
    streamMap = new Map();
    emitter = new TinyEmitter();
    closed = false;
    get streams() {
        return [...this.streamMap.values()];
    }
    addStream(config, suppliedConfig) {
        this.assertOpen();
        const stream = new Stream(config, suppliedConfig, this);
        if (this.streamMap.has(stream.name)) {
            throw new JetStreamError("STREAM_EXISTS", `stream ${stream.name} already exists`);
        }
        this.streamMap.set(stream.name, stream);
        this.streamCreated(stream.info());
        return stream;
    }
    createStream(config, suppliedConfig) {
        return this.addStream(config, suppliedConfig);
    }
    newStream(config, suppliedConfig) {
        return this.addStream(config, suppliedConfig);
    }
    getStream(name) {
        return this.streamMap.get(name);
    }
    lookupStream(name) {
        return this.getStream(name);
    }
    stream(name) {
        return this.getStream(name);
    }
    requireStream(name) {
        const stream = this.getStream(name);
        if (!stream) {
            throw new JetStreamError("STREAM_NOT_FOUND", `stream ${name} was not found`, undefined, 404);
        }
        return stream;
    }
    listStreams() {
        return this.streams;
    }
    deleteStream(name) {
        const stream = this.streamMap.get(name);
        if (!stream) {
            return false;
        }
        this.streamMap.delete(name);
        stream.close();
        this.streamDeleted(name);
        return true;
    }
    removeStream(name) {
        return this.deleteStream(name);
    }
    addConsumer(streamName, config, suppliedConfig) {
        return this.requireStream(streamName).addConsumer(config, suppliedConfig);
    }
    createConsumer(streamName, config, suppliedConfig) {
        return this.addConsumer(streamName, config, suppliedConfig);
    }
    getConsumer(streamName, consumerName) {
        return this.getStream(streamName)?.getConsumer(consumerName);
    }
    consumer(streamName, consumerName) {
        return this.getConsumer(streamName, consumerName);
    }
    publish(streamName, subjectOrMessage, dataOrOptions, suppliedOptions) {
        return this.requireStream(streamName).publish(subjectOrMessage, dataOrOptions, suppliedOptions);
    }
    tick(now = this.clock.now()) {
        for (const stream of this.streamMap.values()) {
            stream.tick(now);
        }
    }
    advanceTime(milliseconds) {
        this.assertOpen();
        if (!Number.isFinite(milliseconds) || milliseconds < 0) {
            throw new RangeError("time advancement must be a non-negative number");
        }
        const target = this.clock.now() + milliseconds;
        let iterations = 0;
        while (true) {
            iterations += 1;
            if (iterations > 1_000_000) {
                throw new Error("time advancement exceeded deadline iteration limit");
            }
            let earliest;
            for (const stream of this.streamMap.values()) {
                const deadline = stream.nextDeadline();
                if (deadline !== undefined &&
                    (earliest === undefined || deadline < earliest)) {
                    earliest = deadline;
                }
            }
            const current = this.clock.now();
            if (earliest !== undefined && earliest <= target) {
                if (earliest > current) {
                    this.clock.advance(earliest - current);
                }
                this.tick(earliest);
                if (earliest <= current && this.clock.now() === current) {
                    const after = this.nextDeadline();
                    if (after !== undefined && after <= current) {
                        this.forceExpire(current);
                    }
                }
                continue;
            }
            if (target > current) {
                this.clock.advance(target - current);
            }
            this.tick(target);
            break;
        }
        return this.clock.now();
    }
    now() {
        return this.clock.now();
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
    close() {
        for (const stream of [...this.streamMap.values()]) {
            stream.close();
        }
        this.streamMap.clear();
        this.closed = true;
        this.emitter.removeAllListeners();
    }
    advisory(advisory) {
        this.advisories.push(advisory);
        this.emitter.emit("advisory", advisory);
    }
    consumerCreated(info) {
        this.emitter.emit("consumerCreated", info);
    }
    consumerDeleted(info) {
        this.emitter.emit("consumerDeleted", info);
    }
    streamCreated(info) {
        this.emitter.emit("streamCreated", info);
    }
    streamDeleted(name) {
        this.emitter.emit("streamDeleted", name);
    }
    nextDeadline() {
        let earliest;
        for (const stream of this.streamMap.values()) {
            const deadline = stream.nextDeadline();
            if (deadline !== undefined &&
                (earliest === undefined || deadline < earliest)) {
                earliest = deadline;
            }
        }
        return earliest;
    }
    forceExpire(now) {
        for (const stream of this.streamMap.values()) {
            for (const consumer of stream.consumers) {
                consumer.tick(now + 0.001);
            }
        }
    }
    assertOpen() {
        if (this.closed) {
            throw new JetStreamError("STREAM_NOT_FOUND", "JetStream engine is closed", undefined, 404);
        }
    }
}
