export { MultipartParseError } from './multipart-errors.ts';
export type { MultipartErrorCode, MultipartErrorDetails } from './multipart-errors.ts';
import { MultipartStreamParser } from './multipart-stream-parser.ts';
import { NestedMultipartStreamParser } from './nested-multipart-parser.ts';

export { MultipartStreamParser } from './multipart-stream-parser.ts';
export { NestedMultipartStreamParser } from './nested-multipart-parser.ts';
export {
  parseContentType,
  extractMultipartBoundary,
} from './content-type.ts';
export {
  findHeaderSeparator,
  parseHeaderBlock,
} from './header-parser.ts';
export {
  findAnchorCandidate,
  matchDashBoundaryAt,
  createDashBoundaryPattern,
  createLineAnchorPattern,
} from './boundary-scanner.ts';

import type {
  MultipartEvent,
  MultipartStreamParserOptions,
  NestedMultipartEvent,
  NestedMultipartParserOptions,
} from './multipart-types.ts';

export type {
  HeaderField,
  MultipartEvent,
  MultipartStreamParserOptions,
  NestedMultipartEvent,
  NestedMultipartParserOptions,
  PreambleEvent,
  BoundaryEvent,
  HeadersEvent,
  DataEvent,
  PartEndEvent,
  EpilogueEvent,
  EndEvent,
  ByteSource,
} from './multipart-types.ts';

export type ParserChunk = Uint8Array | ArrayBuffer | ArrayBufferView;

export function parseMultipartChunks(
  chunks: Iterable<ParserChunk>,
  options: MultipartStreamParserOptions,
): MultipartEvent[] {
  const parser = new MultipartStreamParser(options);
  const events: MultipartEvent[] = [];
  for (const chunk of chunks) {
    events.push(...parser.push(chunk));
  }
  events.push(...parser.end());
  return events;
}

export async function* parseMultipartStream(
  source: AsyncIterable<ParserChunk>,
  options: MultipartStreamParserOptions,
): AsyncGenerator<MultipartEvent> {
  const parser = new MultipartStreamParser(options);
  for await (const chunk of source) {
    yield* parser.push(chunk);
  }
  yield* parser.end();
}

export function parseMultipartBytes(
  bytes: Uint8Array,
  options: MultipartStreamParserOptions,
): MultipartEvent[] {
  return parseMultipartChunks([bytes], options);
}

export function parseNestedMultipartChunks(
  chunks: Iterable<ParserChunk>,
  options: NestedMultipartParserOptions,
): NestedMultipartEvent[] {
  const parser = new NestedMultipartStreamParser(options);
  const events: NestedMultipartEvent[] = [];
  for (const chunk of chunks) {
    events.push(...parser.push(chunk));
  }
  events.push(...parser.end());
  return events;
}

export async function* parseNestedMultipartStream(
  source: AsyncIterable<ParserChunk>,
  options: NestedMultipartParserOptions,
): AsyncGenerator<NestedMultipartEvent> {
  const parser = new NestedMultipartStreamParser(options);
  for await (const chunk of source) {
    yield* parser.push(chunk);
  }
  yield* parser.end();
}

export function parseNestedMultipartBytes(
  bytes: Uint8Array,
  options: NestedMultipartParserOptions,
): NestedMultipartEvent[] {
  return parseNestedMultipartChunks([bytes], options);
}
