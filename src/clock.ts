type ClockListener = (now: number) => void;

export class Clock {
  private offset = 0;

  now(): number {
    return Date.now() + this.offset;
  }

  advance(milliseconds: number): number {
    if (!Number.isFinite(milliseconds) || milliseconds < 0) {
      throw new RangeError("time advancement must be a non-negative number");
    }
    this.offset += milliseconds;
    return this.now();
  }

  setTime(timestamp: number): void {
    if (!Number.isFinite(timestamp)) {
      throw new RangeError("timestamp must be finite");
    }
    this.offset = timestamp - Date.now();
  }

  addListener(listener: ClockListener): () => void {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  }

  notify(now: number): void {
    for (const listener of this.listeners) {
      listener(now);
    }
  }

  private listeners = new Set<ClockListener>();
}

