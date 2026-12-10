import { extractMultipartBoundary } from './content-type.ts';
import { MultipartParseError } from './multipart-errors.ts';
import { MultipartStreamParser } from './multipart-stream-parser.ts';
import type {
  MultipartEvent,
  NestedMultipartEvent,
  NestedMultipartParserOptions,
} from './multipart-types.ts';

const DEFAULT_MAX_NESTING_DEPTH = 32;

interface NestedLayer {
  readonly depth: number;
  readonly pathPrefix: readonly number[];
  readonly parser: MultipartStreamParser;
  activeChild: NestedLayer | null;
}

function annotateEvent(
  layer: NestedLayer,
  event: MultipartEvent,
): NestedMultipartEvent {
  if ('partIndex' in event) {
    return {
      ...event,
      depth: layer.depth,
      path: [...layer.pathPrefix, event.partIndex],
    } as NestedMultipartEvent;
  }

  return {
    ...event,
    depth: layer.depth,
    path: [...layer.pathPrefix],
  } as NestedMultipartEvent;
}

export class NestedMultipartStreamParser {
  private readonly rootParser: MultipartStreamParser;
  private readonly rootLayer: NestedLayer;
  private readonly eventQueue: NestedMultipartEvent[] = [];
  private readonly maxDepth: number;
  private readonly recursive: boolean;
  private readonly maxHeaderBytes?: number;
  private readonly eventHandler?: (event: NestedMultipartEvent) => void;

  constructor(options: NestedMultipartParserOptions) {
    this.maxDepth = options.maxDepth ?? DEFAULT_MAX_NESTING_DEPTH;
    this.recursive = options.recursive ?? true;
    this.maxHeaderBytes = options.maxHeaderBytes;
    this.eventHandler = options.onEvent;

    this.rootParser = new MultipartStreamParser({
      boundary: options.boundary,
      maxHeaderBytes: options.maxHeaderBytes,
    });
    this.rootLayer = {
      depth: 0,
      pathPrefix: [],
      parser: this.rootParser,
      activeChild: null,
    };
  }

  get bufferedBytes(): number {
    let total = this.rootParser.bufferedBytes;
    let layer = this.rootLayer.activeChild;
    while (layer !== null) {
      total += layer.parser.bufferedBytes;
      layer = layer.activeChild;
    }
    return total;
  }

  push(chunk: Uint8Array | ArrayBuffer | ArrayBufferView): NestedMultipartEvent[] {
    this.eventQueue.length = 0;
    const events = this.rootParser.push(chunk);
    for (const event of events) {
      this.dispatch(this.rootLayer, event);
    }
    return this.drainEvents();
  }

  end(): NestedMultipartEvent[] {
    this.eventQueue.length = 0;
    const events = this.rootParser.end();
    for (const event of events) {
      this.dispatch(this.rootLayer, event);
    }
    return this.drainEvents();
  }

  private drainEvents(): NestedMultipartEvent[] {
    const events = this.eventQueue.slice();
    this.eventQueue.length = 0;
    return events;
  }

  private enqueue(
    layer: NestedLayer,
    event: MultipartEvent,
  ): NestedMultipartEvent {
    const annotated = annotateEvent(layer, event);
    this.eventQueue.push(annotated);
    this.eventHandler?.(annotated);
    return annotated;
  }

  private dispatch(layer: NestedLayer, event: MultipartEvent): void {
    if (event.kind === 'headers') {
      if (this.recursive) {
        const boundary = extractMultipartBoundary(event.headers);
        if (boundary !== null) {
          const childDepth = layer.depth + 1;
          const path = [...layer.pathPrefix, event.partIndex];
          if (childDepth > this.maxDepth) {
            const contentType = event.headers.find(
              (header) => header.name.toLowerCase() === 'content-type',
            );
            throw new MultipartParseError(
              'NESTING_LIMIT_EXCEEDED',
              `nested multipart depth ${childDepth} exceeds maxDepth ${this.maxDepth}`,
              contentType?.startOffset ?? event.offset,
              { depth: childDepth, maxDepth: this.maxDepth, path },
            );
          }

          const childParser = new MultipartStreamParser({
            boundary,
            offsetBase: event.bodyOffset,
            maxHeaderBytes: this.maxHeaderBytes,
          });
          layer.activeChild = {
            depth: childDepth,
            pathPrefix: path,
            parser: childParser,
            activeChild: null,
          };
        }
      }

      this.enqueue(layer, event);
      return;
    }

    if (event.kind === 'partEnd') {
      if (layer.activeChild !== null) {
        const child = layer.activeChild;
        const finalEvents = child.parser.end();
        for (const childEvent of finalEvents) {
          this.dispatch(child, childEvent);
        }
        layer.activeChild = null;
      }
      this.enqueue(layer, event);
      return;
    }

    this.enqueue(layer, event);

    if (event.kind === 'data' && layer.activeChild !== null) {
      const child = layer.activeChild;
      const childEvents = child.parser.push(event.data);
      for (const childEvent of childEvents) {
        this.dispatch(child, childEvent);
      }
    }
  }
}
