import { JqLexer } from './jq-stream-parser.ts';
import { FastJqParser, IncompleteInput } from './jq-fast-parser.ts';
import type {
  Diagnostic,
  JqNode,
  ParseJqResult,
  StreamChunk,
  StreamParserHandlers,
  StreamPushResult,
  Token,
} from './jq-stream-parser.ts';

function emptyBatch(): StreamPushResult {
  return { tokens: [], nodes: [], programs: [], diagnostics: [] };
}

function compareDiagnostics(left: Diagnostic, right: Diagnostic): number {
  return (
    left.start.offset - right.start.offset ||
    left.end.offset - right.end.offset ||
    String(left.code).localeCompare(String(right.code)) ||
    left.message.localeCompare(right.message)
  );
}

/**
 * High-throughput streaming host.
 *
 * Lexical state is persisted byte-by-byte.  Completed top-level programs are
 * parsed by the synchronous fast grammar and committed immediately.  A
 * trailing program cut by a chunk boundary is replayed from its token start
 * after the next chunk; chunk boundaries remain observable only through the
 * incremental token events and never through the final AST.
 */
export class FastJqStreamParser {
  private readonly handlers: StreamParserHandlers;
  private readonly lexer: JqLexer;
  private tokenBuffer: Token[] = [];
  private bufferHead = 0;
  private finished = false;
  private closed = false;
  private parserWaiting = false;
  private chunkSawSemicolon = false;
  private batch: StreamPushResult = emptyBatch();
  private eofToken: Token = {
    type: 'eof',
    value: '',
    start: { line: 1, column: 1, offset: 0, byteColumn: 0 },
    end: { line: 1, column: 1, offset: 0, byteColumn: 0 },
  };

  constructor(handlers: StreamParserHandlers = {}) {
    this.handlers = handlers;
    this.lexer = new JqLexer(
      (token) => this.handleLexToken(token),
      (diagnostic) => this.handleDiagnostic(diagnostic),
    );
  }

  push(chunk: StreamChunk): StreamPushResult {
    if (this.closed) throw new Error('FastJqStreamParser: cannot push after finish()');
    const batch = this.beginBatch();
    const tokenCountBefore = this.tokenBuffer.length;
    try {
      this.lexer.feed(chunk);
      if (this.tokenBuffer.length !== tokenCountBefore && (!this.parserWaiting || this.chunkSawSemicolon)) {
        this.drain();
      }
    } catch (error) {
      this.reportInternalError(error);
    }
    return batch;
  }

  write(chunk: StreamChunk): StreamPushResult {
    return this.push(chunk);
  }

  finish(): StreamPushResult {
    if (this.closed) return this.batch;
    this.closed = true;
    this.finished = true;
    const batch = this.beginBatch();
    try {
      this.lexer.finish();
      const position = this.lexer.getPosition();
      this.eofToken = {
        type: 'eof',
        value: '',
        start: { ...position },
        end: { ...position },
      };
      this.drain();
    } catch (error) {
      this.reportInternalError(error);
    }
    return batch;
  }

  end(chunk?: StreamChunk): StreamPushResult {
    if (chunk !== undefined) this.push(chunk);
    return this.finish();
  }

  get isFinished(): boolean {
    return this.closed;
  }

  private beginBatch(): StreamPushResult {
    this.batch = emptyBatch();
    this.chunkSawSemicolon = false;
    return this.batch;
  }

  private handleLexToken(token: Token): void {
    this.batch.tokens.push(token);
    this.handlers.onToken?.(token);
    if (token.type === ';') this.chunkSawSemicolon = true;
    if (token.type !== 'comment') this.tokenBuffer.push(token);
  }

  private handleDiagnostic(diagnostic: Diagnostic): void {
    this.batch.diagnostics.push(diagnostic);
    this.handlers.onDiagnostic?.(diagnostic);
  }

  private reportInternalError(error: unknown): void {
    const position = this.lexer.getPosition();
    this.handleDiagnostic({
      code: 'internal-parser-error',
      message: error instanceof Error ? error.message : String(error),
      severity: 'error',
      start: { ...position },
      end: { ...position },
    });
  }

  private compactBuffer(): void {
    if (this.bufferHead >= this.tokenBuffer.length) {
      this.tokenBuffer.length = 0;
      this.bufferHead = 0;
      return;
    }
    if (this.bufferHead >= 4096 && this.bufferHead * 2 >= this.tokenBuffer.length) {
      this.tokenBuffer.splice(0, this.bufferHead);
      this.bufferHead = 0;
    }
  }

  private drain(): void {
    let iterations = 0;
    while (this.bufferHead < this.tokenBuffer.length) {
      iterations += 1;
      if (iterations > 1_000_000) throw new Error('FastJqStreamParser: parser did not advance');

      const parser = new FastJqParser(
        this.tokenBuffer,
        this.bufferHead,
        this.finished,
        this.eofToken,
      );

      let program: JqNode;
      try {
        program = parser.parseProgram();
      } catch (error) {
        if (error instanceof IncompleteInput) {
          this.parserWaiting = true;
          this.compactBuffer();
          return;
        }
        const position = this.lexer.getPosition();
        const diagnostic: Diagnostic = {
          code: 'internal-parser-error',
          message: error instanceof Error ? error.message : String(error),
          severity: 'error',
          start: { ...position },
          end: { ...position },
        };
        this.handleDiagnostic(diagnostic);
        this.bufferHead = this.tokenBuffer.length;
        this.compactBuffer();
        this.parserWaiting = false;
        return;
      }

      for (const node of parser.nodes) {
        this.batch.nodes.push(node);
        this.handlers.onNode?.(node);
      }
      for (const diagnostic of parser.diagnostics) {
        this.batch.diagnostics.push(diagnostic);
        this.handlers.onDiagnostic?.(diagnostic);
      }
      this.batch.programs.push(program);
      this.handlers.onProgram?.(program);

      this.bufferHead = parser.endPosition;
      this.compactBuffer();
    }
    this.parserWaiting = false;
  }
}

/** Parse complete in-memory input with the fast synchronous kernel. */
export function parseJqFast(
  input: Uint8Array | string | ArrayBuffer | ArrayLike<number>,
  handlers: StreamParserHandlers = {},
): ParseJqResult {
  const bytes =
    typeof input === 'string'
      ? new TextEncoder().encode(input)
      : input instanceof ArrayBuffer
        ? new Uint8Array(input)
        : input instanceof Uint8Array
          ? input
          : Uint8Array.from(input);
  const tokens: Token[] = [];
  const nodes: JqNode[] = [];
  const programs: JqNode[] = [];
  const diagnostics: Diagnostic[] = [];
  const parser = new FastJqStreamParser({
    onToken: (token) => {
      tokens.push(token);
      handlers.onToken?.(token);
    },
    onNode: (node) => {
      nodes.push(node);
      handlers.onNode?.(node);
    },
    onProgram: (program) => {
      programs.push(program);
      handlers.onProgram?.(program);
    },
    onDiagnostic: (diagnostic) => {
      diagnostics.push(diagnostic);
      handlers.onDiagnostic?.(diagnostic);
    },
  });
  parser.push(bytes);
  parser.finish();
  diagnostics.sort(compareDiagnostics);
  return { tokens, nodes, programs, ast: programs, diagnostics };
}

/** Parse chunks with one persistent fast stream session. */
export function parseJqFastChunks(
  chunks: ReadonlyArray<StreamChunk>,
  handlers: StreamParserHandlers = {},
): ParseJqResult {
  const tokens: Token[] = [];
  const nodes: JqNode[] = [];
  const programs: JqNode[] = [];
  const diagnostics: Diagnostic[] = [];
  const parser = new FastJqStreamParser({
    onToken: (token) => {
      tokens.push(token);
      handlers.onToken?.(token);
    },
    onNode: (node) => {
      nodes.push(node);
      handlers.onNode?.(node);
    },
    onProgram: (program) => {
      programs.push(program);
      handlers.onProgram?.(program);
    },
    onDiagnostic: (diagnostic) => {
      diagnostics.push(diagnostic);
      handlers.onDiagnostic?.(diagnostic);
    },
  });
  for (const chunk of chunks) parser.push(chunk);
  parser.finish();
  diagnostics.sort(compareDiagnostics);
  return { tokens, nodes, programs, ast: programs, diagnostics };
}

export { FastJqStreamParser as JqStreamParser, parseJqFast as parseJq, parseJqFastChunks as parseJqChunks };
