/**
 * AST node definitions for the lightweight JavaScript security reviewer.
 *
 * All nodes carry source spans with 1-based line/column positions so that
 * every diagnostic can point back at the exact offending source range.
 */

export interface SourcePos {
  /** Zero-based UTF-16 code unit offset from the start of the source. */
  offset: number;
  /** One-based line number. */
  line: number;
  /** One-based column (UTF-16 code units). */
  column: number;
}

export interface Span {
  start: SourcePos;
  end: SourcePos;
}

export interface NodeBase {
  loc: Span;
}

export interface LiteralNode extends NodeBase {
  type: 'Literal';
  value: string | number | boolean | null;
  /** Raw source text of the literal. */
  raw: string;
  literalKind: 'string' | 'number' | 'boolean' | 'null' | 'regex' | 'bigint';
}

export interface TemplateLiteralNode extends NodeBase {
  type: 'TemplateLiteral';
  /** Cooked literal chunks, length === expressions.length + 1. */
  quasis: string[];
  expressions: ExpressionNode[];
}

export interface IdentifierNode extends NodeBase {
  type: 'Identifier';
  name: string;
}

export interface ThisExpressionNode extends NodeBase {
  type: 'ThisExpression';
}

export interface MemberExpressionNode extends NodeBase {
  type: 'MemberExpression';
  object: ExpressionNode;
  property: ExpressionNode;
  computed: boolean;
  optional: boolean;
}

export interface CallExpressionNode extends NodeBase {
  type: 'CallExpression';
  callee: ExpressionNode;
  args: ExpressionNode[];
  optional: boolean;
}

export interface NewExpressionNode extends NodeBase {
  type: 'NewExpression';
  callee: ExpressionNode;
  args: ExpressionNode[];
}

export interface ImportExpressionNode extends NodeBase {
  type: 'ImportExpression';
  source: ExpressionNode;
}

export interface BinaryExpressionNode extends NodeBase {
  type: 'BinaryExpression';
  operator: string;
  left: ExpressionNode;
  right: ExpressionNode;
}

export interface LogicalExpressionNode extends NodeBase {
  type: 'LogicalExpression';
  operator: '&&' | '||' | '??';
  left: ExpressionNode;
  right: ExpressionNode;
}

export interface UnaryExpressionNode extends NodeBase {
  type: 'UnaryExpression';
  operator: string;
  argument: ExpressionNode;
}

export interface UpdateExpressionNode extends NodeBase {
  type: 'UpdateExpression';
  operator: '++' | '--';
  argument: ExpressionNode;
  prefix: boolean;
}

export interface AssignmentExpressionNode extends NodeBase {
  type: 'AssignmentExpression';
  operator: string;
  left: ExpressionNode;
  right: ExpressionNode;
}

export interface ConditionalExpressionNode extends NodeBase {
  type: 'ConditionalExpression';
  test: ExpressionNode;
  consequent: ExpressionNode;
  alternate: ExpressionNode;
}

export interface SequenceExpressionNode extends NodeBase {
  type: 'SequenceExpression';
  expressions: ExpressionNode[];
}

export interface ArrayExpressionNode extends NodeBase {
  type: 'ArrayExpression';
  elements: (ExpressionNode | null)[];
}

export interface SpreadElementNode extends NodeBase {
  type: 'SpreadElement';
  argument: ExpressionNode;
}

export interface PropertyNode extends NodeBase {
  type: 'Property';
  key: ExpressionNode;
  value: ExpressionNode;
  computed: boolean;
  shorthand: boolean;
  kind: 'init' | 'get' | 'set' | 'method';
}

export interface ObjectExpressionNode extends NodeBase {
  type: 'ObjectExpression';
  properties: (PropertyNode | SpreadElementNode)[];
}

export interface FunctionExpressionNode extends NodeBase {
  type: 'FunctionExpression';
  async: boolean;
  generator: boolean;
  id: IdentifierNode | null;
  params: PatternNode[];
  body: BlockStatementNode;
}

export interface ArrowFunctionNode extends NodeBase {
  type: 'ArrowFunction';
  async: boolean;
  params: PatternNode[];
  body: BlockStatementNode | ExpressionNode;
}

export type ExpressionNode =
  | LiteralNode
  | TemplateLiteralNode
  | IdentifierNode
  | ThisExpressionNode
  | MemberExpressionNode
  | CallExpressionNode
  | NewExpressionNode
  | ImportExpressionNode
  | BinaryExpressionNode
  | LogicalExpressionNode
  | UnaryExpressionNode
  | UpdateExpressionNode
  | AssignmentExpressionNode
  | ConditionalExpressionNode
  | SequenceExpressionNode
  | ArrayExpressionNode
  | ObjectExpressionNode
  | SpreadElementNode
  | PropertyNode
  | FunctionExpressionNode
  | ArrowFunctionNode;

/* ------------------------------- Patterns ------------------------------- */

export interface IdentifierPatternNode extends NodeBase {
  type: 'IdentifierPattern';
  name: string;
}

export interface ObjectPatternPropertyNode extends NodeBase {
  type: 'ObjectPatternProperty';
  key: ExpressionNode;
  value: PatternNode;
  computed: boolean;
  shorthand: boolean;
}

export interface ObjectPatternNode extends NodeBase {
  type: 'ObjectPattern';
  properties: (ObjectPatternPropertyNode | RestElementPatternNode)[];
}

export interface ArrayPatternNode extends NodeBase {
  type: 'ArrayPattern';
  elements: (PatternNode | null)[];
}

export interface RestElementPatternNode extends NodeBase {
  type: 'RestElement';
  argument: PatternNode;
}

export interface AssignmentPatternNode extends NodeBase {
  type: 'AssignmentPattern';
  left: PatternNode;
  right: ExpressionNode;
}

export type PatternNode =
  | IdentifierPatternNode
  | ObjectPatternNode
  | ArrayPatternNode
  | RestElementPatternNode
  | AssignmentPatternNode;

/* ------------------------------ Statements ------------------------------ */

export interface BlockStatementNode extends NodeBase {
  type: 'BlockStatement';
  body: StatementNode[];
}

export interface ExpressionStatementNode extends NodeBase {
  type: 'ExpressionStatement';
  expression: ExpressionNode;
}

export interface VariableDeclaratorNode extends NodeBase {
  type: 'VariableDeclarator';
  id: PatternNode;
  init: ExpressionNode | null;
}

export interface VariableDeclarationNode extends NodeBase {
  type: 'VariableDeclaration';
  kind: 'var' | 'let' | 'const';
  declarations: VariableDeclaratorNode[];
}

export interface FunctionDeclarationNode extends NodeBase {
  type: 'FunctionDeclaration';
  async: boolean;
  generator: boolean;
  id: IdentifierNode;
  params: PatternNode[];
  body: BlockStatementNode;
}

export interface EmptyStatementNode extends NodeBase {
  type: 'EmptyStatement';
}

export interface IfStatementNode extends NodeBase {
  type: 'IfStatement';
  test: ExpressionNode;
  consequent: StatementNode;
  alternate: StatementNode | null;
}

export interface WhileStatementNode extends NodeBase {
  type: 'WhileStatement';
  test: ExpressionNode;
  body: StatementNode;
}

export interface DoWhileStatementNode extends NodeBase {
  type: 'DoWhileStatement';
  test: ExpressionNode;
  body: StatementNode;
}

export interface ForStatementNode extends NodeBase {
  type: 'ForStatement';
  init: VariableDeclarationNode | ExpressionNode | null;
  test: ExpressionNode | null;
  update: ExpressionNode | null;
  body: StatementNode;
}

export interface ForInStatementNode extends NodeBase {
  type: 'ForInStatement';
  left: VariableDeclarationNode | PatternNode | ExpressionNode;
  right: ExpressionNode;
  body: StatementNode;
}

export interface ForOfStatementNode extends NodeBase {
  type: 'ForOfStatement';
  await: boolean;
  left: VariableDeclarationNode | PatternNode | ExpressionNode;
  right: ExpressionNode;
  body: StatementNode;
}

export interface ReturnStatementNode extends NodeBase {
  type: 'ReturnStatement';
  argument: ExpressionNode | null;
}

export interface ThrowStatementNode extends NodeBase {
  type: 'ThrowStatement';
  argument: ExpressionNode;
}

export interface CatchClauseNode extends NodeBase {
  type: 'CatchClause';
  param: PatternNode | null;
  body: BlockStatementNode;
}

export interface TryStatementNode extends NodeBase {
  type: 'TryStatement';
  block: BlockStatementNode;
  handler: CatchClauseNode | null;
  finalizer: BlockStatementNode | null;
}

export interface SwitchCaseNode extends NodeBase {
  type: 'SwitchCase';
  test: ExpressionNode | null;
  consequent: StatementNode[];
}

export interface SwitchStatementNode extends NodeBase {
  type: 'SwitchStatement';
  discriminant: ExpressionNode;
  cases: SwitchCaseNode[];
}

export interface BreakStatementNode extends NodeBase {
  type: 'BreakStatement';
  label: IdentifierNode | null;
}

export interface ContinueStatementNode extends NodeBase {
  type: 'ContinueStatement';
  label: IdentifierNode | null;
}

export interface WithStatementNode extends NodeBase {
  type: 'WithStatement';
  object: ExpressionNode;
  body: StatementNode;
}

export interface LabeledStatementNode extends NodeBase {
  type: 'LabeledStatement';
  label: IdentifierNode;
  body: StatementNode;
}

export interface DebuggerStatementNode extends NodeBase {
  type: 'DebuggerStatement';
}

export type StatementNode =
  | BlockStatementNode
  | ExpressionStatementNode
  | VariableDeclarationNode
  | FunctionDeclarationNode
  | EmptyStatementNode
  | IfStatementNode
  | WhileStatementNode
  | DoWhileStatementNode
  | ForStatementNode
  | ForInStatementNode
  | ForOfStatementNode
  | ReturnStatementNode
  | ThrowStatementNode
  | TryStatementNode
  | SwitchStatementNode
  | BreakStatementNode
  | ContinueStatementNode
  | WithStatementNode
  | LabeledStatementNode
  | DebuggerStatementNode;

export interface ProgramNode extends NodeBase {
  type: 'Program';
  body: StatementNode[];
}

/** Every AST node type, including child nodes that are not top-level unions. */
export type AstNode =
  | ExpressionNode
  | StatementNode
  | PatternNode
  | ProgramNode
  | VariableDeclaratorNode
  | CatchClauseNode
  | SwitchCaseNode
  | ObjectPatternPropertyNode;

/** Utility: build a span from two source positions. */
export function spanFrom(start: SourcePos, end: SourcePos): Span {
  return { start, end };
}
