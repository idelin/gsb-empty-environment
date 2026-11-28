export type EventListener<T> = (event: T) => void;

export class TinyEmitter<Events extends object> {
  private listeners = new Map<keyof Events, Set<EventListener<unknown>>>();

  on<K extends keyof Events>(event: K, listener: EventListener<Events[K]>): () => void {
    let set = this.listeners.get(event);
    if (!set) {
      set = new Set();
      this.listeners.set(event, set);
    }
    set.add(listener as EventListener<unknown>);
    return () => this.off(event, listener);
  }

  once<K extends keyof Events>(event: K, listener: EventListener<Events[K]>): () => void {
    const unsubscribe = this.on(event, (value) => {
      unsubscribe();
      listener(value);
    });
    return unsubscribe;
  }

  off<K extends keyof Events>(event: K, listener: EventListener<Events[K]>): void {
    this.listeners.get(event)?.delete(listener as EventListener<unknown>);
  }

  emit<K extends keyof Events>(event: K, value: Events[K]): void {
    const set = this.listeners.get(event);
    if (!set) {
      return;
    }
    for (const listener of [...set]) {
      listener(value);
    }
  }

  removeAllListeners(event?: keyof Events): void {
    if (event === undefined) {
      this.listeners.clear();
    } else {
      this.listeners.delete(event);
    }
  }
}

export function callableView<T extends object>(
  getter: () => T,
  snapshot: T,
): T & (() => T) {
  const view = getter as T & (() => T);
  for (const [key, value] of Object.entries(snapshot)) {
    Object.defineProperty(view, key, {
      value,
      enumerable: true,
      configurable: true,
      writable: true,
    });
  }
  return view;
}
