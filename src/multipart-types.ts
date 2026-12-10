export interface HeaderField {
  readonly name: string;
  readonly value: string;
  readonly rawName: Uint8Array;
  readonly rawValue: Uint8Array;
  readonly startOffset: number;
  readonly nameOffset: number;
  readonly valueOffset: number;
  readonly folded: boolean;
}

export interface PreambleEvent {
  readonly kind: 'preamble';
  readonly offset: number;
  readonly data: Uint8Array;
}

export interface BoundaryEvent {
  readonly kind: 'boundary';
  readonly partIndex: number;
  readonly offset: number;
  readonly lineEndOffset: number;
  readonly boundary: string;
  readonly closing: boolean;
}

export interface HeadersEvent {
  readonly kind: 'headers';
  readonly partIndex: number;
  readonly offset: number;
  readonly bodyOffset: number;
  readonly headers: readonly HeaderField[];
  readonly rawHeaders: Uint8Array;
}

export interface DataEvent {
  readonly kind: 'data';
  readonly partIndex: number;
  readonly offset: number;
  readonly data: Uint8Array;
}

export interface PartEndEvent {
  readonly kind: 'partEnd';
  readonly partIndex: number;
  readonly offset: number;
  readonly boundaryOffset: number;
  readonly closing: boolean;
}

export interface EpilogueEvent {
  readonly kind: 'epilogue';
  readonly offset: number;
  readonly data: Uint8Array;
}

export interface EndEvent {
  readonly kind: 'end';
  readonly offset: number;
}

export type MultipartEvent =
  | PreambleEvent
  | BoundaryEvent
  | HeadersEvent
  | DataEvent
  | PartEndEvent
  | EpilogueEvent
  | EndEvent;

export interface MultipartStreamParserOptions {
  readonly boundary: string | Uint8Array;
  readonly offsetBase?: number;
  readonly maxHeaderBytes?: number;
  readonly onEvent?: (event: MultipartEvent) => void;
}

export interface NestedMultipartEvent extends MultipartEvent {
  readonly depth: number;
  readonly path: readonly number[];
}

export interface NestedMultipartParserOptions {
  readonly boundary: string | Uint8Array;
  readonly maxDepth?: number;
  readonly recursive?: boolean;
  readonly maxHeaderBytes?: number;
  readonly onEvent?: (event: NestedMultipartEvent) => void;
}

export type ByteSource =
  | Uint8Array
  | ArrayBuffer
  | ArrayBufferView
  | AsyncIterable<Uint8Array | ArrayBuffer | ArrayBufferView>
  | Iterable<Uint8Array | ArrayBuffer | ArrayBufferView>;
