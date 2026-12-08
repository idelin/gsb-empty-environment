export {
  IncrementalLexer,
  tokenize,
  tokenizeDetailed,
  lexChunks,
  decodeToken,
  sliceTokenBytes,
  PrevCategory,
  RESIDENT_STATE_LIMIT,
  lex,
  default,
} from './lexer.ts';
export type {
  Token,
  TokenKind,
  TokenSink,
  LexDiagnostic,
  DiagnosticCode,
  LexerOptions,
  LexFinishResult,
  TokenizeResult,
  PrevCategoryValue,
} from './lexer.ts';
