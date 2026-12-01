/**
 * Public result types of the static security review engine.
 */

export type Severity = 'error' | 'warning';

export type Confidence = 'high' | 'medium' | 'low';

/**
 * A single security finding. Locations are 1-based lines/columns and point
 * at the offending AST node in the submitted source.
 */
export interface Diagnostic {
  /** Stable machine-readable rule code, e.g. `PROTOTYPE_POLLUTION`. */
  code: string;
  /** Alias of {@link code} for integrations that prefer `ruleId`. */
  ruleId: string;
  severity: Severity;
  message: string;
  /** 1-based line of the node start. */
  line: number;
  /** 1-based column of the node start. */
  column: number;
  /** 1-based line of the node end (inclusive-ish exclusive span end). */
  endLine: number;
  /** 1-based column of the node end. */
  endColumn: number;
  /** Optional confidence of the finding. */
  confidence?: Confidence;
  /** Short source excerpt of the offending range. */
  evidence?: string;
  /** Optional machine-readable data, e.g. resolved dangerous key. */
  detail?: Record<string, string | number | boolean>;
}

export interface ReviewOptions {
  /** Reject sources longer than this many UTF-16 code units (default 1 MiB). */
  maxSourceLength?: number;
  /** Maximum parser recursion depth (default 256). */
  maxParseDepth?: number;
  /**
   * When true (default), warning-severity findings still make `ok` false?
   * No: `ok`/`allowed` reflect error-severity findings only. Warnings are
   * always reported.
   */
}

export interface ReviewResult {
  /** True when the source parsed and no error-severity findings exist. */
  ok: boolean;
  /** Alias of {@link ok}: the script is allowed into the sandbox. */
  allowed: boolean;
  /** Alias of {@link ok} for scanner-style APIs. */
  safe: boolean;
  /** Every diagnostic (errors and warnings), ordered by source position. */
  diagnostics: Diagnostic[];
  /** Error-severity diagnostics. */
  errors: Diagnostic[];
  /** Warning-severity diagnostics. */
  warnings: Diagnostic[];
  errorCount: number;
  warningCount: number;
  /** Present when lexing/parsing failed and the source was fail-closed. */
  parseError: Diagnostic | null;
  /** Engine version identifier. */
  engine: string;
}
