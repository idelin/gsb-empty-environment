export class Clock {
    offset = 0;
    now() {
        return Date.now() + this.offset;
    }
    advance(milliseconds) {
        if (!Number.isFinite(milliseconds) || milliseconds < 0) {
            throw new RangeError("time advancement must be a non-negative number");
        }
        this.offset += milliseconds;
        return this.now();
    }
    setTime(timestamp) {
        if (!Number.isFinite(timestamp)) {
            throw new RangeError("timestamp must be finite");
        }
        this.offset = timestamp - Date.now();
    }
    addListener(listener) {
        this.listeners.add(listener);
        return () => this.listeners.delete(listener);
    }
    notify(now) {
        for (const listener of this.listeners) {
            listener(now);
        }
    }
    listeners = new Set();
}
