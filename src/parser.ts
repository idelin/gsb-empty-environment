/**
 * Recursive-descent JavaScript parser built on top of {@link Lexer}.
 *
 * Covers the grammar surface required by the security engine: variable
 * declarations (with destructuring patterns and defaults), function and
 * arrow functions, object/array literals (including methods, spreads and
 * computed keys), destructuring assignment patterns, member access (`.` and
 * `[...]`, optional chaining), template literals, `+`/string concatenation
 * (as ordinary binary expressions), conditional/logical/arithmetic operators,
 * if/while/do/for/in/of/switch, try/catch/finally, with, break/continue and
 * labels.
 *
 * Recursion depth is capped and malformed input raises {@link ParseError};
 * the public review entry point converts both lexer and parser failures into
 * fail-closed diagnostics.
 */

import type {
  ArrayExpressionNode,
  ArrowFunctionNode,
  AssignmentExpressionNode,
  BlockStatementNode,
  CallExpressionNode,
  ConditionalExpressionNode,
  DoWhileStatementNode,
  ExpressionStatementNode,
  ExpressionNode,
  IfStatementNode,
  LabeledStatementNode,
  FunctionDeclarationNode,
  FunctionExpressionNode,
  IdentifierNode,
  LiteralNode,
  MemberExpressionNode,
  NewExpressionNode,
  ObjectExpressionNode,
  PatternNode,
  ProgramNode,
  PropertyNode,
  ReturnStatementNode,
  SourcePos,
  Span,
  StatementNode,
  SwitchStatementNode,
  TemplateLiteralNode,
  ThrowStatementNode,
  TryStatementNode,
  UnaryExpressionNode,
  VariableDeclarationNode,
  WhileStatementNode,
  WithStatementNode,
} from './ast.ts';
import { Lexer } from './lexer.ts';
import type { TemplateData, Token } from './lexer.ts';

export const MAX_PARSE_DEPTH = 256;

export class ParseError extends Error {
  readonly pos: SourcePos;
  readonly code: string;
  constructor(message: string, pos: SourcePos, code = 'SYNTAX_ERROR') {
    super(message);
    this.name = 'ParseError';
    this.pos = pos;
    this.code = code;
  }
}

const ASSIGNMENT_OPERATORS = new Set([
  '=', '+=', '-=', '*=', '/=', '%=', '<<=', '>>=', '>>>=',
  '&=', '|=', '^=', '**=', '&&=', '||=', '??=',
]);

const BINARY_PRECEDENCE: Record<string, number> = {
  '||': 1,
  '??': 1,
  '&&': 2,
  '|': 3,
  '^': 4,
  '&': 5,
  '==': 6,
  '!=': 6,
  '===': 6,
  '!==': 6,
  '<': 7,
  '>': 7,
  '<=': 7,
  '>=': 7,
  instanceof: 7,
  in: 7,
  '<<': 8,
  '>>': 8,
  '>>>': 8,
  '+': 9,
  '-': 9,
  '*': 10,
  '/': 10,
  '%': 10,
  '**': 11,
};

const UNARY_KEYWORDS = new Set(['typeof', 'void', 'delete', 'await']);

export class Parser {
  private readonly tokens: Token[];
  private idx = 0;
  private depth = 0;
  /** Maps offsets in this parser's source to root-source positions. */
  private readonly resolvePos: (pos: SourcePos) => SourcePos;

  constructor(tokens: Token[], resolvePos?: (pos: SourcePos) => SourcePos) {
    this.tokens = tokens;
    this.resolvePos = resolvePos ?? ((pos: SourcePos): SourcePos => pos);
  }

  /** Convenience: lex and parse a full source string. */
  static parse(source: string): ProgramNode {
    const tokens = new Lexer(source).tokenize();
    const parser = new Parser(tokens);
    return parser.parseProgram();
  }

  /* ------------------------------ helpers ------------------------------ */

  private cur(): Token {
    return this.tokens[this.idx] ?? this.tokens[this.tokens.length - 1];
  }

  private peekAt(offset: number): Token | undefined {
    return this.tokens[this.idx + offset];
  }

  private last(): Token {
    return this.tokens[Math.max(0, this.idx - 1)];
  }

  private at(text: string): boolean {
    return this.cur().text === text;
  }

  private eat(text: string): boolean {
    if (this.at(text)) {
      this.idx += 1;
      return true;
    }
    return false;
  }

  private next(): Token {
    const token = this.cur();
    if (this.idx < this.tokens.length - 1) this.idx += 1;
    return token;
  }

  private fail(message: string, pos?: SourcePos, code = 'SYNTAX_ERROR'): ParseError {
    return new ParseError(message, this.resolvePos(pos ?? this.cur().start), code);
  }

  private loc(start: SourcePos, end: SourcePos): Span {
    return { start: this.resolvePos(start), end: this.resolvePos(end) };
  }

  private currentLocStart(): SourcePos {
    return this.cur().start;
  }

  private enterDepth(): void {
    this.depth += 1;
    if (this.depth > MAX_PARSE_DEPTH) {
      throw this.fail(
        `源码嵌套深度超过安全上限（${MAX_PARSE_DEPTH} 层），已拒绝解析`,
        this.cur().start,
        'PARSE_DEPTH_EXCEEDED',
      );
    }
  }

  private leaveDepth(): void {
    this.depth -= 1;
  }

  private expect(text: string): Token {
    if (!this.at(text)) {
      const got = this.cur();
      throw this.fail(
        `期望记号 "${text}"，但遇到 "${got.text || '<EOF>'}"`,
        got.start,
      );
    }
    return this.next();
  }

  private consumeStatementTerminator(endLine: number): void {
    if (this.eat(';')) return;
    const current = this.cur();
    if (current.kind === 'eof' || current.text === '}') return;
    if (current.start.line > endLine) return; // ASI
    throw this.fail(`语句结尾缺少分号，意外遇到 "${current.text || '<EOF>'}"`, current.start);
  }

  /* ----------------------------- program ------------------------------ */

  parseProgram(): ProgramNode {
    const start = this.cur().start;
    const body: StatementNode[] = [];
    while (this.cur().kind !== 'eof') {
      body.push(this.parseStatement());
    }
    return { type: 'Program', body, loc: this.loc(start, this.last().end) };
  }

  private parseStatement(): StatementNode {
    this.enterDepth();
    try {
      const token = this.cur();
      switch (token.text) {
        case '{':
          return this.parseBlock();
        case ';': {
          const start = token.start;
          this.next();
          return { type: 'EmptyStatement', loc: this.loc(start, token.end) };
        }
        case 'var':
        case 'let':
        case 'const': {
          const declaration = this.parseVariableDeclaration();
          this.consumeStatementTerminator(declaration.loc.end.line);
          return declaration;
        }
        case 'function':
          return this.parseFunctionDeclaration();
        case 'if':
          return this.parseIfStatement();
        case 'while':
          return this.parseWhileStatement();
        case 'do':
          return this.parseDoWhileStatement();
        case 'for':
          return this.parseForStatement();
        case 'return':
          return this.parseReturnStatement();
        case 'throw':
          return this.parseThrowStatement();
        case 'try':
          return this.parseTryStatement();
        case 'switch':
          return this.parseSwitchStatement();
        case 'with':
          return this.parseWithStatement();
        case 'break':
          return this.parseBreakContinue('BreakStatement');
        case 'continue':
          return this.parseBreakContinue('ContinueStatement');
        case 'debugger': {
          const start = token.start;
          this.next();
          this.consumeStatementTerminator(token.end.line);
          return { type: 'DebuggerStatement', loc: this.loc(start, this.last().end) };
        }
        default:
          if (token.kind === 'ident' && this.peekAt(1)?.text === ':') {
            return this.parseLabeledStatement();
          }
          return this.parseExpressionStatement();
      }
    } finally {
      this.leaveDepth();
    }
  }

  private parseBlock(): BlockStatementNode {
    const start = this.cur().start;
    this.expect('{');
    const body: StatementNode[] = [];
    while (!this.at('}') && this.cur().kind !== 'eof') {
      body.push(this.parseStatement());
    }
    this.expect('}');
    return { type: 'BlockStatement', body, loc: this.loc(start, this.last().end) };
  }

  /* -------------------------- declarations ---------------------------- */

  private parseVariableDeclaration(): import('./ast.ts').VariableDeclarationNode {
    const start = this.cur().start;
    const kindToken = this.next();
    const kind = kindToken.text as 'var' | 'let' | 'const';
    const declarations: import('./ast.ts').VariableDeclaratorNode[] = [];
    for (;;) {
      const declaratorStart = this.cur().start;
      const id = this.parsePattern();
      let init: ExpressionNode | null = null;
      if (this.eat('=')) {
        init = this.parseAssignment();
      }
      declarations.push({
        type: 'VariableDeclarator',
        id,
        init,
        loc: this.loc(declaratorStart, init ? init.loc.end : this.last().end),
      });
      if (this.eat(',')) continue;
      break;
    }
    return {
      type: 'VariableDeclaration',
      kind,
      declarations,
      loc: this.loc(start, this.last().end),
    };
  }

  private parseFunctionDeclaration(): FunctionDeclarationNode {
    const start = this.cur().start;
    this.expect('function');
    const generator = this.eat('*');
    const idToken = this.cur();
    if (idToken.kind !== 'ident') {
      throw this.fail('函数声明需要函数名', idToken.start);
    }
    this.next();
    const id: IdentifierNode = {
      type: 'Identifier', name: idToken.text,
      loc: this.loc(idToken.start, idToken.end),
    };
    const params = this.parseParameters();
    const body = this.parseBlock();
    return {
      type: 'FunctionDeclaration', async: false, generator, id, params, body,
      loc: this.loc(start, body.loc.end),
    };
  }

  private parseFunctionExpression(asyncFlag: boolean): FunctionExpressionNode {
    const start = this.cur().start;
    this.expect('function');
    const generator = this.eat('*');
    let id: IdentifierNode | null = null;
    if (this.cur().kind === 'ident' && !this.at('(')) {
      const idToken = this.next();
      id = {
        type: 'Identifier', name: idToken.text,
        loc: this.loc(idToken.start, idToken.end),
      };
    }
    const params = this.parseParameters();
    const body = this.parseBlock();
    return {
      type: 'FunctionExpression', async: asyncFlag, generator, id, params, body,
      loc: this.loc(start, body.loc.end),
    };
  }

  private parseParameters(): PatternNode[] {
    this.expect('(');
    const params: PatternNode[] = [];
    while (!this.at(')') && this.cur().kind !== 'eof') {
      if (this.eat('...')) {
        const restStart = this.last().start;
        const argument = this.parsePattern();
        params.push({
          type: 'RestElement', argument,
          loc: this.loc(restStart, argument.loc.end),
        });
      } else {
        params.push(this.parseParameter());
      }
      if (this.eat(',')) {
        if (this.at(')')) break;
        continue;
      }
      break;
    }
    this.expect(')');
    return params;
  }

  private parseParameter(): PatternNode {
    const pattern = this.parsePattern();
    if (this.eat('=')) {
      const right = this.parseAssignment();
      return {
        type: 'AssignmentPattern', left: pattern, right,
        loc: this.loc(pattern.loc.start, right.loc.end),
      };
    }
    return pattern;
  }

  /* ----------------------------- patterns ----------------------------- */

  private parsePattern(): PatternNode {
    const token = this.cur();
    if (token.text === '{') return this.parseObjectPattern();
    if (token.text === '[') return this.parseArrayPattern();
    if (token.kind === 'ident') {
      this.next();
      return {
        type: 'IdentifierPattern', name: token.text,
        loc: this.loc(token.start, token.end),
      };
    }
    throw this.fail(`期望绑定模式（标识符、{...} 或 [...]），遇到 "${token.text}"`, token.start);
  }

  private parseObjectPattern(): PatternNode {
    const start = this.cur().start;
    this.expect('{');
    const properties: (
      | import('./ast.ts').ObjectPatternPropertyNode
      | import('./ast.ts').RestElementPatternNode
    )[] = [];
    while (!this.at('}') && this.cur().kind !== 'eof') {
      if (this.eat('...')) {
        const restStart = this.last().start;
        const argument = this.parsePattern();
        properties.push({
          type: 'RestElement',
          argument,
          loc: this.loc(restStart, argument.loc.end),
        });
        if (this.eat(',')) continue;
        break;
      }
      const keyResult = this.parsePatternKey();
      const key = keyResult.node;
      let value: PatternNode;
      let shorthand = false;
      if (this.eat(':')) {
        value = this.parsePattern();
      } else if (key.type === 'Identifier') {
        shorthand = true;
        value = {
          type: 'IdentifierPattern', name: key.name,
          loc: key.loc,
        };
      } else {
        throw this.fail('解构模式中属性键后需要 ":"', key.loc.start);
      }
      if (this.eat('=')) {
        const right = this.parseAssignment();
        value = {
          type: 'AssignmentPattern', left: value, right,
          loc: this.loc(value.loc.start, right.loc.end),
        };
      }
      properties.push({
        type: 'ObjectPatternProperty', key, value,
        computed: keyResult.computed,
        shorthand,
        loc: this.loc(key.loc.start, value.loc.end),
      });
      if (this.eat(',')) continue;
      break;
    }
    this.expect('}');
    return {
      type: 'ObjectPattern', properties,
      loc: this.loc(start, this.last().end),
    };
  }

  private parsePatternKey(): { node: ExpressionNode; computed: boolean } {
    if (this.eat('[')) {
      const key = this.parseExpression();
      this.expect(']');
      return { node: key, computed: true };
    }
    const token = this.cur();
    if (token.kind === 'ident' || token.kind === 'string' || token.kind === 'number') {
      this.next();
      return { node: this.tokenToKeyExpression(token), computed: false };
    }
    throw this.fail(`期望属性键，遇到 "${token.text}"`, token.start);
  }

  private parseArrayPattern(): PatternNode {
    const start = this.cur().start;
    this.expect('[');
    const elements: (PatternNode | null)[] = [];
    while (!this.at(']') && this.cur().kind !== 'eof') {
      if (this.at(',')) {
        elements.push(null);
        this.next();
        continue;
      }
      if (this.eat('...')) {
        const argument = this.parsePattern();
        elements.push({
          type: 'RestElement', argument,
          loc: this.loc(argument.loc.start, argument.loc.end),
        });
      } else {
        let element = this.parsePattern();
        if (this.eat('=')) {
          const right = this.parseAssignment();
          element = {
            type: 'AssignmentPattern', left: element, right,
            loc: this.loc(element.loc.start, right.loc.end),
          };
        }
        elements.push(element);
      }
      if (this.eat(',')) continue;
      break;
    }
    this.expect(']');
    return { type: 'ArrayPattern', elements, loc: this.loc(start, this.last().end) };
  }

  /* ----------------------------- statements --------------------------- */

  private parseExpressionStatement(): ExpressionStatementNode {
    const start = this.cur().start;
    const expression = this.parseExpression();
    this.consumeStatementTerminator(expression.loc.end.line);
    return {
      type: 'ExpressionStatement', expression,
      loc: this.loc(start, expression.loc.end),
    };
  }

  private parseIfStatement(): IfStatementNode {
    const start = this.cur().start;
    this.expect('if');
    this.expect('(');
    const test = this.parseExpression();
    this.expect(')');
    const consequent = this.parseStatement();
    let alternate: StatementNode | null = null;
    if (this.eat('else')) alternate = this.parseStatement();
    return {
      type: 'IfStatement', test, consequent, alternate,
      loc: this.loc(start, alternate ? alternate.loc.end : consequent.loc.end),
    };
  }

  private parseWhileStatement(): WhileStatementNode {
    const start = this.cur().start;
    this.expect('while');
    this.expect('(');
    const test = this.parseExpression();
    this.expect(')');
    const body = this.parseStatement();
    return { type: 'WhileStatement', test, body, loc: this.loc(start, body.loc.end) };
  }

  private parseDoWhileStatement(): DoWhileStatementNode {
    const start = this.cur().start;
    this.expect('do');
    const body = this.parseStatement();
    this.expect('while');
    this.expect('(');
    const test = this.parseExpression();
    this.expect(')');
    this.eat(';');
    return { type: 'DoWhileStatement', test, body, loc: this.loc(start, this.last().end) };
  }

  private parseForStatement(): StatementNode {
    const start = this.cur().start;
    this.expect('for');
    const awaitFlag = this.eat('await');
    this.expect('(');

    let init: VariableDeclarationNode | ExpressionNode | null = null;
    if (!this.at(';')) {
      if (this.at('var') || this.at('let') || this.at('const')) {
        init = this.parseVariableDeclaration();
      } else {
        init = this.parseExpression();
      }
    }

    if (this.at('in') || this.at('of')) {
      const kind = this.next().text as 'in' | 'of';
      const right = this.parseExpression();
      this.expect(')');
      const body = this.parseStatement();
      if (kind === 'in') {
        return {
          type: 'ForInStatement',
          left: init as import('./ast.ts').ForInStatementNode['left'],
          right, body, loc: this.loc(start, body.loc.end),
        };
      }
      return {
        type: 'ForOfStatement', await: awaitFlag,
        left: init as import('./ast.ts').ForOfStatementNode['left'],
        right, body, loc: this.loc(start, body.loc.end),
      };
    }

    this.expect(';');
    const test = this.at(';') ? null : this.parseExpression();
    this.expect(';');
    const update = this.at(')') ? null : this.parseExpression();
    this.expect(')');
    const body = this.parseStatement();
    return {
      type: 'ForStatement', init, test, update, body,
      loc: this.loc(start, body.loc.end),
    };
  }

  private parseReturnStatement(): ReturnStatementNode {
    const start = this.cur().start;
    this.expect('return');
    let argument: ExpressionNode | null = null;
    if (!this.at(';') && !this.at('}') && this.cur().kind !== 'eof' &&
        this.cur().start.line === this.last().end.line) {
      argument = this.parseExpression();
    } else if (!this.at(';') && !this.at('}') && this.cur().kind !== 'eof') {
      // ASI after `return` on a new line: leave argument null.
    }
    this.consumeStatementTerminator(argument ? argument.loc.end.line : this.last().end.line);
    return {
      type: 'ReturnStatement', argument,
      loc: this.loc(start, argument ? argument.loc.end : this.last().end),
    };
  }

  private parseThrowStatement(): ThrowStatementNode {
    const start = this.cur().start;
    this.expect('throw');
    const argument = this.parseExpression();
    this.consumeStatementTerminator(argument.loc.end.line);
    return { type: 'ThrowStatement', argument, loc: this.loc(start, argument.loc.end) };
  }

  private parseTryStatement(): TryStatementNode {
    const start = this.cur().start;
    this.expect('try');
    const block = this.parseBlock();
    let handler: import('./ast.ts').CatchClauseNode | null = null;
    let finalizer: BlockStatementNode | null = null;
    if (this.eat('catch')) {
      const catchStart = this.last().start;
      let param: PatternNode | null = null;
      if (this.eat('(')) {
        param = this.parseParameter();
        this.expect(')');
      }
      const body = this.parseBlock();
      handler = {
        type: 'CatchClause', param, body,
        loc: this.loc(catchStart, body.loc.end),
      };
    }
    if (this.eat('finally')) {
      finalizer = this.parseBlock();
    }
    if (!handler && !finalizer) {
      throw this.fail('try 语句必须包含 catch 或 finally', start);
    }
    const end = finalizer ? finalizer.loc.end : handler ? handler.loc.end : block.loc.end;
    return { type: 'TryStatement', block, handler, finalizer, loc: this.loc(start, end) };
  }

  private parseSwitchStatement(): SwitchStatementNode {
    const start = this.cur().start;
    this.expect('switch');
    this.expect('(');
    const discriminant = this.parseExpression();
    this.expect(')');
    this.expect('{');
    const cases: import('./ast.ts').SwitchCaseNode[] = [];
    while (!this.at('}') && this.cur().kind !== 'eof') {
      const caseStart = this.cur().start;
      let test: ExpressionNode | null = null;
      if (this.eat('case')) {
        test = this.parseExpression();
        this.expect(':');
      } else if (this.eat('default')) {
        this.expect(':');
      } else {
        throw this.fail(`switch 体内期望 case/default，遇到 "${this.cur().text}"`, this.cur().start);
      }
      const consequent: StatementNode[] = [];
      while (!this.at('case') && !this.at('default') && !this.at('}') &&
             this.cur().kind !== 'eof') {
        consequent.push(this.parseStatement());
      }
      cases.push({
        type: 'SwitchCase', test, consequent,
        loc: this.loc(caseStart, this.last().end),
      });
    }
    this.expect('}');
    return {
      type: 'SwitchStatement', discriminant, cases,
      loc: this.loc(start, this.last().end),
    };
  }

  private parseWithStatement(): WithStatementNode {
    const start = this.cur().start;
    this.expect('with');
    this.expect('(');
    const object = this.parseExpression();
    this.expect(')');
    const body = this.parseStatement();
    return { type: 'WithStatement', object, body, loc: this.loc(start, body.loc.end) };
  }

  private parseBreakContinue(kind: 'BreakStatement' | 'ContinueStatement'): StatementNode {
    const start = this.cur().start;
    this.next();
    let label: IdentifierNode | null = null;
    if (this.cur().kind === 'ident' && !this.at(';') &&
        this.cur().start.line === this.last().end.line) {
      const token = this.next();
      label = { type: 'Identifier', name: token.text, loc: this.loc(token.start, token.end) };
    }
    this.consumeStatementTerminator(this.last().end.line);
    return { type: kind, label, loc: this.loc(start, this.last().end) } as StatementNode;
  }

  private parseLabeledStatement(): LabeledStatementNode {
    const labelToken = this.cur();
    this.next();
    this.expect(':');
    const label: IdentifierNode = {
      type: 'Identifier', name: labelToken.text,
      loc: this.loc(labelToken.start, labelToken.end),
    };
    const body = this.parseStatement();
    return { type: 'LabeledStatement', label, body, loc: this.loc(labelToken.start, body.loc.end) };
  }

  /* ---------------------------- expressions -------------------------- */

  parseExpression(): ExpressionNode {
    this.enterDepth();
    try {
      let expression = this.parseAssignment();
      if (this.at(',')) {
        const expressions: ExpressionNode[] = [expression];
        while (this.eat(',')) {
          expressions.push(this.parseAssignment());
        }
        expression = {
          type: 'SequenceExpression', expressions,
          loc: this.loc(expressions[0].loc.start, expressions[expressions.length - 1].loc.end),
        };
      }
      return expression;
    } finally {
      this.leaveDepth();
    }
  }

  private parseAssignment(): ExpressionNode {
    const start = this.cur().start;
    const left = this.parseConditional();
    const operatorToken = this.cur();
    if (operatorToken.kind === 'punct' && ASSIGNMENT_OPERATORS.has(operatorToken.text)) {
      this.next();
      const right = this.parseAssignment();
      const node: AssignmentExpressionNode = {
        type: 'AssignmentExpression',
        operator: operatorToken.text,
        left,
        right,
        loc: this.loc(start, right.loc.end),
      };
      return node;
    }
    return left;
  }

  private parseConditional(): ExpressionNode {
    const test = this.parseBinary(0);
    if (this.eat('?')) {
      const start = test.loc.start;
      const consequent = this.parseAssignment();
      this.expect(':');
      const alternate = this.parseAssignment();
      const node: ConditionalExpressionNode = {
        type: 'ConditionalExpression', test, consequent, alternate,
        loc: this.loc(start, alternate.loc.end),
      };
      return node;
    }
    return test;
  }

  private parseBinary(minPrecedence: number): ExpressionNode {
    let left = this.parseUnary();
    for (;;) {
      const operatorToken = this.cur();
      const operator = operatorToken.text;
      const precedence = BINARY_PRECEDENCE[operator];
      if (precedence === undefined || precedence < minPrecedence) break;
      this.next();
      const nextMin = operator === '**' ? precedence : precedence + 1;
      const right = this.parseBinary(nextMin);
      if (operator === '&&' || operator === '||' || operator === '??') {
        const node: import('./ast.ts').LogicalExpressionNode = {
          type: 'LogicalExpression',
          operator: operator as '&&' | '||' | '??',
          left, right,
          loc: this.loc(left.loc.start, right.loc.end),
        };
        left = node;
      } else {
        const node: import('./ast.ts').BinaryExpressionNode = {
          type: 'BinaryExpression', operator, left, right,
          loc: this.loc(left.loc.start, right.loc.end),
        };
        left = node;
      }
    }
    return left;
  }

  private parseUnary(): ExpressionNode {
    const token = this.cur();
    if (token.kind === 'punct' && (token.text === '!' || token.text === '~' ||
        token.text === '+' || token.text === '-')) {
      this.next();
      const argument = this.parseUnary();
      const node: UnaryExpressionNode = {
        type: 'UnaryExpression', operator: token.text, argument,
        loc: this.loc(token.start, argument.loc.end),
      };
      return node;
    }
    if (token.kind === 'ident' && UNARY_KEYWORDS.has(token.text)) {
      this.next();
      const argument = this.parseUnary();
      const node: UnaryExpressionNode = {
        type: 'UnaryExpression', operator: token.text, argument,
        loc: this.loc(token.start, argument.loc.end),
      };
      return node;
    }
    if (token.kind === 'punct' && (token.text === '++' || token.text === '--')) {
      this.next();
      const argument = this.parseUnary();
      return {
        type: 'UpdateExpression', operator: token.text as '++' | '--',
        argument, prefix: true,
        loc: this.loc(token.start, argument.loc.end),
      };
    }
    if (token.kind === 'ident' && token.text === 'new') {
      return this.parseNewExpression();
    }
    return this.parsePostfix();
  }

  private parseNewExpression(): NewExpressionNode {
    const start = this.cur().start;
    this.expect('new');
    const calleePrimary = this.parsePrimary();
    const callee = this.runPostfixLoop(calleePrimary, false);
    const args = this.at('(') ? this.parseArguments() : [];
    let node: NewExpressionNode = {
      type: 'NewExpression', callee, args,
      loc: this.loc(start, args.length ? this.last().end : callee.loc.end),
    };
    node = this.runPostfixLoop(node, true) as NewExpressionNode;
    return node;
  }

  private parsePostfix(): ExpressionNode {
    return this.runPostfixLoop(this.parsePrimary(), true);
  }

  /**
   * Consume member access / calls / postfix updates after a primary node.
   * When `allowCalls` is false only member chains are consumed (used for the
   * callee of `new`, whose argument list is parsed separately).
   */
  private runPostfixLoop(initial: ExpressionNode, allowCalls: boolean): ExpressionNode {
    let expr = initial;
    let optionalPending = false;
    for (;;) {
      const token = this.cur();
      if (token.text === '?.') {
        this.next();
        if (this.at('[') || this.at('(')) {
          optionalPending = true;
          continue;
        }
        const propertyToken = this.cur();
        if (propertyToken.kind !== 'ident') {
          throw this.fail('可选链 "?." 后需要属性名', propertyToken.start);
        }
        this.next();
        const property: IdentifierNode = {
          type: 'Identifier', name: propertyToken.text,
          loc: this.loc(propertyToken.start, propertyToken.end),
        };
        const member: MemberExpressionNode = {
          type: 'MemberExpression', object: expr, property,
          computed: false, optional: true,
          loc: this.loc(expr.loc.start, propertyToken.end),
        };
        expr = member;
        continue;
      }
      if (token.text === '.') {
        this.next();
        const propertyToken = this.cur();
        if (propertyToken.kind !== 'ident') {
          throw this.fail('成员访问 "." 后需要属性名', propertyToken.start);
        }
        this.next();
        const property: IdentifierNode = {
          type: 'Identifier', name: propertyToken.text,
          loc: this.loc(propertyToken.start, propertyToken.end),
        };
        const member: MemberExpressionNode = {
          type: 'MemberExpression', object: expr, property,
          computed: false, optional: optionalPending,
          loc: this.loc(expr.loc.start, propertyToken.end),
        };
        optionalPending = false;
        expr = member;
        continue;
      }
      if (token.text === '[') {
        this.next();
        const property = this.parseExpression();
        this.expect(']');
        const member: MemberExpressionNode = {
          type: 'MemberExpression', object: expr, property,
          computed: true, optional: optionalPending,
          loc: this.loc(expr.loc.start, this.last().end),
        };
        optionalPending = false;
        expr = member;
        continue;
      }
      if (token.text === '(' && allowCalls) {
        const args = this.parseArguments();
        const call: CallExpressionNode = {
          type: 'CallExpression', callee: expr, args,
          optional: optionalPending,
          loc: this.loc(expr.loc.start, this.last().end),
        };
        optionalPending = false;
        expr = call;
        continue;
      }
      if ((token.text === '++' || token.text === '--') && !optionalPending) {
        this.next();
        expr = {
          type: 'UpdateExpression', operator: token.text as '++' | '--',
          argument: expr, prefix: false,
          loc: this.loc(expr.loc.start, token.end),
        };
        continue;
      }
      break;
    }
    return expr;
  }

  private parseArguments(): ExpressionNode[] {
    const open = this.cur();
    if (open.text !== '(') throw this.fail('期望调用参数列表 "("', open.start);
    this.next();
    const args: ExpressionNode[] = [];
    while (!this.at(')') && this.cur().kind !== 'eof') {
      if (this.eat('...')) {
        const argument = this.parseAssignment();
        args.push({
          type: 'SpreadElement', argument,
          loc: this.loc(open.start, argument.loc.end),
        });
      } else {
        args.push(this.parseAssignment());
      }
      if (this.eat(',')) continue;
      break;
    }
    this.expect(')');
    return args;
  }

  private parsePrimary(): ExpressionNode {
    const token = this.cur();
    const start = token.start;
    switch (token.kind) {
      case 'eof':
        throw this.fail('源码意外结束，表达式不完整', token.start);
      case 'number': {
        this.next();
        const raw = token.text;
        const literal: LiteralNode = {
          type: 'Literal',
          value: typeof token.value === 'number' ? token.value : null,
          raw,
          literalKind: raw.endsWith('n') ? 'bigint' : 'number',
          loc: this.loc(start, token.end),
        };
        return literal;
      }
      case 'string': {
        this.next();
        return {
          type: 'Literal', value: typeof token.value === 'string' ? token.value : '',
          raw: token.text, literalKind: 'string',
          loc: this.loc(start, token.end),
        };
      }
      case 'regex': {
        this.next();
        return {
          type: 'Literal', value: null, raw: token.text, literalKind: 'regex',
          loc: this.loc(start, token.end),
        };
      }
      case 'template':
        this.next(); // consume the template token (sub-expressions are re-parsed)
        return this.parseTemplateLiteral(token);
      case 'punct':
        if (token.text === '(') return this.parseParenOrArrow();
        if (token.text === '[') return this.parseArrayLiteral();
        if (token.text === '{') return this.parseObjectLiteral();
        throw this.fail(`意外的记号 "${token.text}"`, token.start);
      case 'ident':
        return this.parseIdentifierPrimary(token);
      default:
        throw this.fail(`无法解析的记号类型 ${token.kind}`, token.start);
    }
  }

  private parseIdentifierPrimary(token: Token): ExpressionNode {
    if (token.text === 'this') {
      this.next();
      return { type: 'ThisExpression', loc: this.loc(token.start, token.end) };
    }
    if (token.text === 'true' || token.text === 'false') {
      this.next();
      return {
        type: 'Literal', value: token.text === 'true', raw: token.text,
        literalKind: 'boolean', loc: this.loc(token.start, token.end),
      };
    }
    if (token.text === 'null') {
      this.next();
      return {
        type: 'Literal', value: null, raw: token.text, literalKind: 'null',
        loc: this.loc(token.start, token.end),
      };
    }
    if (token.text === 'import' && this.peekAt(1)?.text === '(') {
      this.next(); // import
      this.expect('(');
      const source = this.parseAssignment();
      this.expect(')');
      return {
        type: 'ImportExpression', source,
        loc: this.loc(token.start, this.last().end),
      };
    }
    if (token.text === 'function') {
      return this.parseFunctionExpression(false);
    }
    if (token.text === 'async') {
      const saved = this.idx;
      try {
        this.next(); // async
        if (this.at('function')) return this.parseFunctionExpression(true);
        if (this.cur().kind === 'ident' && this.peekAt(1)?.text === '=>') {
          const paramToken = this.cur();
          this.next();
          this.expect('=>');
          const param: PatternNode = {
            type: 'IdentifierPattern', name: paramToken.text,
            loc: this.loc(paramToken.start, paramToken.end),
          };
          const body = this.parseArrowBody();
          const arrow: ArrowFunctionNode = {
            type: 'ArrowFunction', async: true, params: [param], body,
            loc: this.loc(token.start, body.loc.end),
          };
          return arrow;
        }
        if (this.at('(')) {
          const params = this.parseArrowParameterList();
          if (params && this.at('=>')) {
            this.next();
            const body = this.parseArrowBody();
            return {
              type: 'ArrowFunction', async: true, params, body,
              loc: this.loc(token.start, body.loc.end),
            };
          }
        }
      } catch (error) {
        if (error instanceof ParseError) {
          this.idx = saved;
        } else {
          throw error;
        }
      }
      this.idx = saved;
    }

    // Single-identifier arrow: `x => ...`.
    if (token.kind === 'ident' && this.peekAt(1)?.text === '=>') {
      this.next(); // identifier
      this.expect('=>');
      const param: PatternNode = {
        type: 'IdentifierPattern', name: token.text,
        loc: this.loc(token.start, token.end),
      };
      const body = this.parseArrowBody();
      return {
        type: 'ArrowFunction', async: false, params: [param], body,
        loc: this.loc(token.start, body.loc.end),
      };
    }

    this.next();
    return {
      type: 'Identifier', name: token.text,
      loc: this.loc(token.start, token.end),
    } satisfies IdentifierNode;
  }

  private parseArrowBody(): BlockStatementNode | ExpressionNode {
    if (this.at('{')) return this.parseBlock();
    return this.parseAssignment();
  }

  /**
   * Try to parse a parenthesized arrow parameter list. Returns null when the
   * parentheses are a grouping expression instead (caller backtracks).
   */
  private parseArrowParameterList(): PatternNode[] | null {
    this.expect('(');
    const params: PatternNode[] = [];
    while (!this.at(')') && this.cur().kind !== 'eof') {
      if (this.eat('...')) {
        const argument = this.parsePattern();
        params.push({
          type: 'RestElement', argument,
          loc: this.loc(argument.loc.start, argument.loc.end),
        });
      } else {
        params.push(this.parseParameter());
      }
      if (this.eat(',')) {
        if (this.at(')')) break;
        continue;
      }
      break;
    }
    this.expect(')');
    return params;
  }

  private parseParenOrArrow(): ExpressionNode {
    const saved = this.idx;
    try {
      this.expect('(');
      const params = this.parseArrowParameterListRest();
      if (params !== null && this.at('=>')) {
        this.next();
        const body = this.parseArrowBody();
        const arrow: ArrowFunctionNode = {
          type: 'ArrowFunction', async: false, params, body,
          loc: this.loc(this.tokens[saved].start, body.loc.end),
        };
        return arrow;
      }
    } catch (error) {
      if (error instanceof ParseError) {
        this.idx = saved;
        return this.parseGrouping();
      }
      throw error;
    }
    this.idx = saved;
    return this.parseGrouping();
  }

  /** Parse params inside an already-opened `(`; null if it is not a param list. */
  private parseArrowParameterListRest(): PatternNode[] | null {
    const params: PatternNode[] = [];
    while (!this.at(')') && this.cur().kind !== 'eof') {
      if (this.eat('...')) {
        const argument = this.parsePattern();
        params.push({
          type: 'RestElement', argument,
          loc: this.loc(argument.loc.start, argument.loc.end),
        });
      } else {
        params.push(this.parseParameter());
      }
      if (this.eat(',')) {
        if (this.at(')')) break;
        continue;
      }
      break;
    }
    if (!this.at(')')) return null;
    this.next();
    return params;
  }

  private parseGrouping(): ExpressionNode {
    this.expect('(');
    const expression = this.parseExpression();
    this.expect(')');
    return expression;
  }

  private parseArrayLiteral(): ArrayExpressionNode {
    const start = this.cur().start;
    this.expect('[');
    const elements: (ExpressionNode | null)[] = [];
    while (!this.at(']') && this.cur().kind !== 'eof') {
      if (this.at(',')) {
        elements.push(null);
        this.next();
        continue;
      }
      if (this.eat('...')) {
        const argument = this.parseAssignment();
        elements.push({
          type: 'SpreadElement', argument,
          loc: this.loc(start, argument.loc.end),
        });
      } else {
        elements.push(this.parseAssignment());
      }
      if (this.eat(',')) continue;
      break;
    }
    this.expect(']');
    return { type: 'ArrayExpression', elements, loc: this.loc(start, this.last().end) };
  }

  private parseObjectLiteral(): ObjectExpressionNode {
    const start = this.cur().start;
    this.expect('{');
    const properties: (PropertyNode | import('./ast.ts').SpreadElementNode)[] = [];
    while (!this.at('}') && this.cur().kind !== 'eof') {
      const generator = this.eat('*');
      if (!generator && this.eat('...')) {
        const argument = this.parseAssignment();
        properties.push({
          type: 'SpreadElement', argument,
          loc: this.loc(start, argument.loc.end),
        });
        if (this.eat(',')) continue;
        break;
      }
      const key = this.parseObjectKey();

      if (!key.computed && key.node.type === 'Identifier' &&
          (key.node.name === 'get' || key.node.name === 'set') &&
          (this.cur().kind === 'ident' || this.at('[')) && !this.at(':')) {
        const kind = key.node.name as 'get' | 'set';
        const realKey = this.parseObjectKey();
        const method = this.parseMethodRest(generator);
        properties.push({
          type: 'Property', key: realKey.node, value: method,
          computed: realKey.computed, shorthand: false, kind,
          loc: this.loc(key.node.loc.start, method.loc.end),
        });
      } else if (this.at(':')) {
        this.next();
        const value = this.parseAssignment();
        properties.push({
          type: 'Property', key: key.node, value,
          computed: key.computed, shorthand: false, kind: 'init',
          loc: this.loc(key.node.loc.start, value.loc.end),
        });
      } else if (this.at('(')) {
        const method = this.parseMethodRest(generator);
        properties.push({
          type: 'Property', key: key.node, value: method,
          computed: key.computed, shorthand: false, kind: 'method',
          loc: this.loc(key.node.loc.start, method.loc.end),
        });
      } else if (key.node.type === 'Identifier') {
        properties.push({
          type: 'Property', key: key.node, value: key.node,
          computed: false, shorthand: true, kind: 'init',
          loc: key.node.loc,
        });
      } else {
        throw this.fail('对象字面量属性需要 ":" 或方法参数列表', key.node.loc.start);
      }
      if (this.eat(',')) continue;
      break;
    }
    this.expect('}');
    return { type: 'ObjectExpression', properties, loc: this.loc(start, this.last().end) };
  }

  private parseObjectKey(): { node: ExpressionNode; computed: boolean } {
    if (this.eat('[')) {
      const node = this.parseExpression();
      this.expect(']');
      return { node, computed: true };
    }
    const token = this.cur();
    if (token.kind === 'ident' || token.kind === 'string' || token.kind === 'number') {
      this.next();
      return { node: this.tokenToKeyExpression(token), computed: false };
    }
    throw this.fail(`期望对象属性键，遇到 "${token.text}"`, token.start);
  }

  private tokenToKeyExpression(token: Token): ExpressionNode {
    if (token.kind === 'string') {
      return {
        type: 'Literal', value: typeof token.value === 'string' ? token.value : '',
        raw: token.text, literalKind: 'string',
        loc: this.loc(token.start, token.end),
      };
    }
    if (token.kind === 'number') {
      return {
        type: 'Literal', value: typeof token.value === 'number' ? token.value : null,
        raw: token.text, literalKind: 'number',
        loc: this.loc(token.start, token.end),
      };
    }
    return {
      type: 'Identifier', name: token.text,
      loc: this.loc(token.start, token.end),
    } satisfies IdentifierNode;
  }

  private parseMethodRest(generator: boolean): FunctionExpressionNode {
    const start = this.cur().start;
    const params = this.parseParameters();
    const body = this.parseBlock();
    return {
      type: 'FunctionExpression', async: false, generator, id: null,
      params, body, loc: this.loc(start, body.loc.end),
    };
  }

  private parseTemplateLiteral(token: Token): TemplateLiteralNode {
    const data = token.value as TemplateData;
    const expressions: ExpressionNode[] = data.substitutions.map((sub) => {
      try {
        const subTokens = new Lexer(sub.source).tokenize();
        const outerResolve = this.resolvePos;
        const nestedResolve = (pos: SourcePos): SourcePos =>
          outerResolve({
            offset: sub.start.offset + pos.offset,
            line: pos.line,
            column: pos.column,
          });
        const subParser = new Parser(subTokens, nestedResolve);
        const expression = subParser.parseExpression();
        if (subParser.cur().kind !== 'eof') {
          throw subParser.fail('模板替换表达式后存在多余记号', subParser.cur().start);
        }
        return expression;
      } catch (error) {
        if (error instanceof ParseError) throw error;
        throw this.fail(
          `模板字符串替换表达式解析失败：${error instanceof Error ? error.message : String(error)}`,
          token.start,
        );
      }
    });
    return {
      type: 'TemplateLiteral',
      quasis: data.quasis,
      expressions,
      loc: this.loc(token.start, token.end),
    };
  }
}

