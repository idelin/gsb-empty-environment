/**
 * Public entry point of the zero-dependency JavaScript static security
 * review engine.
 *
 * @example
 * ```ts
 * import { reviewScript } from './src/index.ts';
 *
 * const result = reviewScript(userScriptSource);
 * if (!result.ok) {
 *   for (const d of result.diagnostics) console.log(d.line, d.code, d.message);
 * }
 * ```
 *
 * The engine never executes the reviewed source. It lexes and parses it with
 * the built-in recursive-descent parser, then runs constant folding,
 * alias/taint propagation and escape-primitive checks. Lex/parse failures and
 * over-deep nesting produce error diagnostics and a fail-closed result.
 */

import { LexError, Lexer } from './lexer.ts';
import { ParseError, Parser } from './parser.ts';
import { SecurityAnalyzer } from './analyzer.ts';
import { ENGINE_NAME, ENGINE_VERSION } from './rules.ts';
import type { Diagnostic, ReviewOptions, ReviewResult } from './types.ts';

export type { Diagnostic, ReviewOptions, ReviewResult, Severity, Confidence } from './types.ts';
export { Lexer, LexError } from './lexer.ts';
export type { Token, TokenKind, TemplateData } from './lexer.ts';
export { Parser, ParseError, MAX_PARSE_DEPTH } from './parser.ts';
export { SecurityAnalyzer } from './analyzer.ts';
export { constantFold, foldString } from './fold.ts';
export * from './ast.ts';

const DEFAULT_MAX_SOURCE_LENGTH = 1_000_000;

function buildResult(
  diagnostics: Diagnostic[],
  parseError: Diagnostic | null,
): ReviewResult {
  const errors = diagnostics.filter((d) => d.severity === 'error');
  const warnings = diagnostics.filter((d) => d.severity === 'warning');
  const ok = errors.length === 0;
  return {
    ok,
    allowed: ok,
    safe: ok,
    diagnostics,
    errors,
    warnings,
    errorCount: errors.length,
    warningCount: warnings.length,
    parseError,
    engine: `${ENGINE_NAME}@${ENGINE_VERSION}`,
  };
}

function errorDiagnostic(
  code: string,
  message: string,
  line: number,
  column: number,
): Diagnostic {
  return {
    code,
    ruleId: code,
    severity: 'error',
    message,
    line,
    column,
    endLine: line,
    endColumn: column + 1,
    confidence: 'high',
  };
}

/**
 * Review a JavaScript rule script source string.
 *
 * This function is total: it never throws for malformed or hostile input;
 * any failure is converted into an error-severity diagnostic and a
 * fail-closed (`ok === false`) result.
 */
export function reviewScript(source: string, options: ReviewOptions = {}): ReviewResult {
  if (typeof source !== 'string') {
    const diagnostic = errorDiagnostic(
      'INVALID_INPUT',
      '审查引擎只接受字符串类型的脚本源码。',
      1,
      1,
    );
    return buildResult([diagnostic], diagnostic);
  }

  const maxLength = options.maxSourceLength ?? DEFAULT_MAX_SOURCE_LENGTH;
  if (source.length === 0) {
    // Empty script is trivially safe (no statements).
    return buildResult([], null);
  }
  if (source.length > maxLength) {
    const diagnostic = errorDiagnostic(
      'SOURCE_TOO_LARGE',
      `脚本源码长度 ${source.length} 超过安全上限 ${maxLength} 个字符，已 fail-closed 拒绝。`,
      1,
      1,
    );
    return buildResult([diagnostic], diagnostic);
  }

  let program;
  try {
    const tokens = new Lexer(source).tokenize();
    const parser = new Parser(tokens);
    program = parser.parseProgram();
  } catch (error) {
    if (error instanceof LexError || error instanceof ParseError) {
      const code = error instanceof ParseError ? error.code : 'LEX_ERROR';
      const diagnostic = errorDiagnostic(
        code === 'PARSE_DEPTH_EXCEEDED' ? 'PARSE_DEPTH_EXCEEDED' : 'SYNTAX_ERROR',
        `源码词法/语法审查失败（fail-closed）：${error.message}`,
        error.pos.line,
        error.pos.column,
      );
      diagnostic.detail = { phase: error instanceof LexError ? 'lexer' : 'parser' };
      return buildResult([diagnostic], diagnostic);
    }
    const diagnostic = errorDiagnostic(
      'ENGINE_ERROR',
      `审查引擎在解析阶段发生内部错误，已 fail-closed 拒绝：${
        error instanceof Error ? error.message : String(error)
      }`,
      1,
      1,
    );
    return buildResult([diagnostic], diagnostic);
  }

  try {
    const analyzer = new SecurityAnalyzer(source);
    const diagnostics = analyzer.analyze(program);
    return buildResult(diagnostics, null);
  } catch (error) {
    const diagnostic = errorDiagnostic(
      'ANALYSIS_ERROR',
      `安全分析阶段发生内部错误，已 fail-closed 拒绝：${
        error instanceof Error ? error.message : String(error)
      }`,
      1,
      1,
    );
    return buildResult([diagnostic], diagnostic);
  }
}

/** Alias of {@link reviewScript} for scanner-style integrations. */
export function review(source: string, options?: ReviewOptions): ReviewResult {
  return reviewScript(source, options);
}

/** Returns true when the script is allowed into the sandbox. */
export function isScriptAllowed(source: string, options?: ReviewOptions): boolean {
  return reviewScript(source, options).ok;
}

/** Scanner-style aliases for integrations that prefer other naming. */
export const analyzeScript = reviewScript;
export const scanScript = reviewScript;
export const auditScript = reviewScript;

/**
 * Thin class wrapper for service-side wiring:
 * ```ts
 * const engine = new SecurityReviewEngine();
 * const result = engine.review(scriptSource);
 * ```
 */
export class SecurityReviewEngine {
  review(source: string, options?: ReviewOptions): ReviewResult {
    return reviewScript(source, options);
  }
  isAllowed(source: string, options?: ReviewOptions): boolean {
    return isScriptAllowed(source, options);
  }
}

export default {
  reviewScript,
  review,
  isScriptAllowed,
  analyzeScript,
  scanScript,
  auditScript,
  SecurityReviewEngine,
};
