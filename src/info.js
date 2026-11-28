export class TinyEmitter {
    listeners = new Map();
    on(event, listener) {
        let set = this.listeners.get(event);
        if (!set) {
            set = new Set();
            this.listeners.set(event, set);
        }
        set.add(listener);
        return () => this.off(event, listener);
    }
    once(event, listener) {
        const unsubscribe = this.on(event, (value) => {
            unsubscribe();
            listener(value);
        });
        return unsubscribe;
    }
    off(event, listener) {
        this.listeners.get(event)?.delete(listener);
    }
    emit(event, value) {
        const set = this.listeners.get(event);
        if (!set) {
            return;
        }
        for (const listener of [...set]) {
            listener(value);
        }
    }
    removeAllListeners(event) {
        if (event === undefined) {
            this.listeners.clear();
        }
        else {
            this.listeners.delete(event);
        }
    }
}
export function callableView(getter, snapshot) {
    const view = getter;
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
