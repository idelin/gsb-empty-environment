import type {
  Diagnostic,
  JqNode,
  Position,
  Span,
  Token,
  TokenType,
} from './jq-stream-parser.ts';

export class IncompleteInput extends Error {
  readonly start: number;

  constructor(start: number) {
    super('More tokens are required');
    this.name = 'IncompleteInput';
    this.start = start;
  }
}

class FastParseAbort extends Error {
  readonly diagnostic: Diagnostic;

  constructor(diagnostic: Diagnostic) {
    super(diagnostic.message);
    this.name = 'FastParseAbort';
    this.diagnostic = diagnostic;
  }
}

const OPEN_BRACKETS = new Set<TokenType>(['(', '[', '{']);
const CLOSE_BRACKETS = new Set<TokenType>([')', ']', '}']);
const ASSIGNMENT_OPERATORS = new Set<TokenType>([
  '=',
  '+=',
  '-=',
  '*=',
  '/=',
  '%=',
  '|=',
  '//=',
]);

function tokenLabel(token: Token): string {
  if (token.type === 'identifier') return token.value;
  if (token.type === 'variable') return `$${token.name ?? ''}`;
  if (token.type === 'format') return `@${token.name ?? ''}`;
  if (token.type === 'number') return `number ${token.value}`;
  if (token.type === 'string-start') return 'string';
  if (token.type === 'interpolation-start') return '\\(';
  if (token.type === 'interpolation-end') return ')';
  if (token.type === 'string-end') return '"';
  if (token.type === 'eof') return 'end of input';
  return `'${token.value}'`;
}

function infixPrecedence(token: Token): number | null {
  if (token.type === '|') return 1;
  if (token.type === ',') return 2;
  if (ASSIGNMENT_OPERATORS.has(token.type)) return 3;
  if (token.type === '//') return 4;
  if (token.type === 'identifier' && token.value === 'or') return 5;
  if (token.type === 'identifier' && token.value === 'and') return 6;
  if (token.type === '==' || token.type === '!=') return 7;
  if (token.type === '<' || token.type === '>' || token.type === '<=' || token.type === '>=') {
    return 8;
  }
  if (token.type === '+' || token.type === '-') return 9;
  if (token.type === '*' || token.type === '/' || token.type === '%') return 10;
  return null;
}

function startsExpression(token: Token): boolean {
  switch (token.type) {
    case 'identifier':
    case 'variable':
    case 'format':
    case 'number':
    case 'string-start':
    case 'interpolation-start':
    case '(':
    case '[':
    case '{':
    case '.':
    case '..':
    case '+':
    case '-':
      return true;
    default:
      return false;
  }
}

interface ParseExpressionOptions {
  stopAtComma?: boolean;
  noAs?: boolean;
}

/** Synchronous recursive-descent parser over an available token prefix. */
export class FastJqParser {
  readonly nodes: JqNode[] = [];
  readonly diagnostics: Diagnostic[] = [];
  private position: number;
  private readonly tokens: Token[];
  private readonly eof: boolean;
  private readonly eofToken: Token;

  constructor(
    tokens: Token[],
    start: number,
    eof: boolean,
    eofToken: Token,
  ) {
    this.tokens = tokens;
    this.eof = eof;
    this.eofToken = eofToken;
    this.position = start;
  }

  get endPosition(): number {
    return this.position;
  }

  private peek(): Token {
    const token = this.tokens[this.position];
    if (token) return token;
    if (this.eof) return this.eofToken;
    throw new IncompleteInput(this.position);
  }

  private take(): Token {
    const token = this.peek();
    if (token.type !== 'eof') this.position += 1;
    return token;
  }

  private report(
    code: string,
    message: string,
    start: Position | Token,
    end: Position | Token,
  ): Diagnostic {
    const startPosition = 'start' in start ? start.start : start;
    const endPosition = 'end' in end ? end.end : end;
    const diagnostic: Diagnostic = {
      code,
      message,
      severity: 'error',
      start: startPosition,
      end: endPosition,
    };
    this.diagnostics.push(diagnostic);
    return diagnostic;
  }

  private fail(code: string, message: string, start: Position | Token, end: Position | Token): never {
    throw new FastParseAbort(this.report(code, message, start, end));
  }

  private node(
    type: string,
    start: Position | Token,
    end: Position | Token,
    properties: Record<string, unknown> = {},
  ): JqNode {
    const startPosition = 'start' in start ? start.start : start;
    const endPosition = 'end' in end ? end.end : end;
    const node: JqNode = {
      type,
      start: startPosition,
      end: endPosition,
      ...properties,
    };
    this.nodes.push(node);
    return node;
  }

  private expectToken(type: TokenType, code: string, message?: string): Token {
    const token = this.peek();
    if (token.type !== type) {
      this.fail(code, message ?? `Expected ${type} but found ${tokenLabel(token)}`, token, token);
    }
    return this.take();
  }

  private expectKeyword(value: string, code = 'expected-keyword', message?: string): Token {
    const token = this.peek();
    if (token.type !== 'identifier' || token.value !== value) {
      this.fail(
        code,
        message ?? `Expected keyword '${value}' but found ${tokenLabel(token)}`,
        token,
        token,
      );
    }
    return this.take();
  }

  parseProgram(): JqNode {
    const startToken = this.peek();
    try {
      const expression = this.parseExpression(0);
      const terminator = this.peek();
      if (terminator.type === ';') {
        this.take();
      } else if (terminator.type !== 'eof') {
        this.fail(
          'expected-semicolon',
          `Expected ';' or end of program but found ${tokenLabel(terminator)}`,
          terminator,
          terminator,
        );
      }
      return this.node('program', startToken, expression.end, { expression });
    } catch (error) {
      if (!(error instanceof FastParseAbort)) throw error;
      const recoveredEnd = this.recoverToSemicolon();
      return this.node('error-program', startToken, recoveredEnd, {
        message: error.diagnostic.message,
        diagnostic: error.diagnostic,
      });
    }
  }

  private recoverToSemicolon(): Position {
    let bracketDepth = 0;
    let end = this.eofToken.end;
    for (;;) {
      const token = this.peek();
      if (token.type === 'eof') return token.end;
      if (token.type === ';' && bracketDepth === 0) {
        this.take();
        return token.end;
      }
      if (OPEN_BRACKETS.has(token.type)) bracketDepth += 1;
      if (CLOSE_BRACKETS.has(token.type) && bracketDepth > 0) bracketDepth -= 1;
      if (token.type === 'interpolation-start') bracketDepth += 1;
      if (token.type === 'interpolation-end' && bracketDepth > 0) bracketDepth -= 1;
      this.take();
      end = token.end;
    }
  }

  private parseExpression(minimumPrecedence = 0, options: ParseExpressionOptions = {}): JqNode {
    let left = this.parseUnary();
    for (;;) {
      const token = this.peek();
      if (token.type === 'eof') break;
      if (
        !options.noAs &&
        minimumPrecedence === 0 &&
        token.type === 'identifier' &&
        token.value === 'as'
      ) {
        return this.parseBindingExpression(left);
      }
      if (options.stopAtComma && token.type === ',') break;
      const precedence = infixPrecedence(token);
      if (precedence === null || precedence < minimumPrecedence) break;

      this.take();
      const next = this.peek();
      if (!startsExpression(next)) {
        if (token.type === '|') {
          this.fail(
            'dangling-pipe',
            `Dangling pipe: expected an expression after '|' at line ${token.start.line}, column ${token.start.column}`,
            token.start,
            token.end,
          );
        }
        this.fail(
          'missing-operand',
          `Missing right-hand operand after ${tokenLabel(token)}`,
          token.start,
          token.end,
        );
      }
      const right = this.parseExpression(precedence + 1);
      left = this.node('binary', left.start, right.end, { operator: token.value, left, right });
    }
    return left;
  }

  private parseBindingExpression(source: JqNode): JqNode {
    const asToken = this.take();
    const pattern = this.parseBindingPattern();
    this.expectToken('|', 'expected-pipe', "Expected '|' after an 'as' binding");
    const body = this.parseExpression(0);
    return this.node('binding', source.start, body.end, {
      source,
      pattern,
      asToken: { line: asToken.start.line, column: asToken.start.column, offset: asToken.start.offset },
      body,
    });
  }

  private parseBindingPattern(): JqNode {
    const token = this.peek();
    if (token.type === 'variable') {
      const variable = this.take();
      if (!variable.name) this.fail('invalid-binding', 'Expected a variable name after $ in binding', variable, variable);
      return this.node('binding-pattern', variable.start, variable.end, { kind: 'variable', name: variable.name });
    }
    if (token.type === '[') {
      const open = this.take();
      const patterns: JqNode[] = [];
      if (this.peek().type !== ']') {
        for (;;) {
          patterns.push(this.parseBindingPattern());
          const separator = this.peek();
          if (separator.type === ',') {
            this.take();
            continue;
          }
          if (separator.type === ']') break;
          this.fail('invalid-binding', 'Expected , or ] in array binding pattern', separator, separator);
        }
      }
      const close = this.expectToken(']', 'invalid-binding', 'Unclosed array binding pattern');
      return this.node('binding-pattern', open.start, close.end, { kind: 'array', patterns });
    }
    if (token.type === '{') {
      const open = this.take();
      const entries: Array<{ key: JqNode; pattern: JqNode }> = [];
      if (this.peek().type !== '}') {
        for (;;) {
          const keyToken = this.peek();
          let key: JqNode;
          if (keyToken.type === 'identifier') {
            const keyConsumed = this.take();
            key = this.node('literal', keyConsumed, keyConsumed, { kind: 'string', value: keyConsumed.value });
          } else if (keyToken.type === 'string-start') {
            key = this.parseStringLiteral();
          } else {
            this.fail('invalid-binding', 'Expected property name in object binding pattern', keyToken, keyToken);
          }
          this.expectToken(':', 'expected-colon', "Expected ':' in object binding pattern");
          const pattern = this.parseBindingPattern();
          entries.push({ key, pattern });
          const separator = this.peek();
          if (separator.type === ',') {
            this.take();
            continue;
          }
          if (separator.type === '}') break;
          this.fail('invalid-binding', 'Expected , or } in object binding pattern', separator, separator);
        }
      }
      const close = this.expectToken('}', 'invalid-binding', 'Unclosed object binding pattern');
      return this.node('binding-pattern', open.start, close.end, { kind: 'object', entries });
    }
    this.fail(
      'invalid-binding',
      `Expected a $variable binding or binding pattern but found ${tokenLabel(token)}`,
      token,
      token,
    );
  }

  private parseUnary(): JqNode {
    const token = this.peek();
    if (token.type === 'identifier') {
      switch (token.value) {
        case 'not': {
          const operator = this.take();
          const argument = this.parseUnary();
          return this.node('unary', operator.start, argument.end, { operator: 'not', argument });
        }
        case 'def':
          return this.parseDef();
        case 'if':
          return this.parseIf();
        case 'try':
          return this.parseTry();
        case 'reduce':
          return this.parseReduce(false);
        case 'foreach':
          return this.parseReduce(true);
        case 'label':
          return this.parseLabel();
        case 'break':
          return this.parseBreak();
        default:
          break;
      }
    }
    if (token.type === '-' || token.type === '+') {
      const operator = this.take();
      const argument = this.parseUnary();
      return this.node('unary', operator.start, argument.end, { operator: operator.value, argument });
    }
    return this.parsePostfix();
  }

  private parsePostfix(): JqNode {
    let expression = this.parseAtom();
    for (;;) {
      const token = this.peek();
      if (token.type === '?') {
        const question = this.take();
        expression = this.node('optional', expression.start, question.end, { expression });
        continue;
      }
      if (token.type === '.') {
        const dot = this.take();
        const next = this.peek();
        if (next.type === 'identifier') {
          const name = this.take();
          expression = this.node('field', expression.start, name.end, {
            name: name.value,
            object: expression.type === 'identity' && expression.end.offset === expression.start.offset ? null : expression,
          });
          continue;
        }
        this.fail('unexpected-token', `Expected a field name after '.' but found ${tokenLabel(next)}`, dot, dot.end);
      }
      if (token.type === '[') {
        expression = this.parseIndex(expression);
        continue;
      }
      if (token.type === '(') {
        expression = this.parseCall(expression);
        continue;
      }
      break;
    }
    return expression;
  }

  private parseAtom(): JqNode {
    const token = this.peek();
    switch (token.type) {
      case 'identifier': {
        const consumed = this.take();
        if (consumed.value === 'null') return this.node('literal', consumed, consumed, { kind: 'null', value: null, raw: consumed.value });
        if (consumed.value === 'true' || consumed.value === 'false') {
          return this.node('literal', consumed, consumed, { kind: 'boolean', value: consumed.value === 'true', raw: consumed.value });
        }
        return this.node('identifier', consumed, consumed, { name: consumed.value });
      }
      case 'variable': {
        const consumed = this.take();
        if (!consumed.name) this.fail('invalid-variable', 'Expected a variable name after $', consumed, consumed.end);
        return this.node('variable', consumed, consumed, { name: consumed.name });
      }
      case 'format': {
        const consumed = this.take();
        if (!consumed.name) this.fail('invalid-format', 'Expected a format name after @', consumed, consumed.end);
        const next = this.peek();
        if (next.type === 'string-start') {
          const string = this.parseStringLiteral();
          return this.node('formatted-string', consumed.start, string.end, { format: consumed.name, string });
        }
        return this.node('format', consumed, consumed, { name: consumed.name });
      }
      case 'number': {
        const consumed = this.take();
        const value = Number(consumed.value);
        if (!Number.isFinite(value)) this.report('invalid-number', `Invalid numeric literal ${consumed.value}`, consumed, consumed);
        return this.node('literal', consumed, consumed, { kind: 'number', value: Number.isFinite(value) ? value : null, raw: consumed.value });
      }
      case 'string-start':
        return this.parseStringLiteral();
      case '(': {
        const open = this.take();
        if (this.peek().type === ')') {
          const close = this.take();
          this.fail('unexpected-token', 'Empty parentheses are not a valid expression', open, close);
        }
        const expression = this.parseExpression(0);
        const close = this.expectToken(')', 'unexpected-token', 'Unclosed parenthesized expression');
        return this.node('group', open.start, close.end, { expression });
      }
      case '{':
        return this.parseObject();
      case '[':
        return this.parseArray();
      case '.': {
        const dot = this.take();
        const next = this.peek();
        if (next.type === 'identifier') {
          const name = this.take();
          return this.node('field', dot.start, name.end, { name: name.value, object: null });
        }
        return this.node('identity', dot, dot, {});
      }
      case '..': {
        const consumed = this.take();
        return this.node('recurse', consumed, consumed, {});
      }
      case 'eof':
        this.fail('unexpected-token', 'Unexpected end of input', token, token);
      default:
        this.fail('unexpected-token', `Unexpected ${tokenLabel(token)}`, token, token);
    }
  }

  private parseStringLiteral(): JqNode {
    const open = this.expectToken('string-start', 'unterminated-string', 'Expected opening double quote');
    const parts: JqNode[] = [];
    let staticValue = '';
    let interpolated = false;
    for (;;) {
      const token = this.peek();
      if (token.type === 'string-text') {
        const text = this.take();
        staticValue += text.value;
        parts.push(this.node('string-text-part', text, text, { value: text.value }));
        continue;
      }
      if (token.type === 'string-escape') {
        const escape = this.take();
        const decoded = escape.decoded ?? escape.value;
        staticValue += decoded;
        parts.push(this.node('string-escape-part', escape, escape, { raw: escape.value, decoded }));
        continue;
      }
      if (token.type === 'interpolation-start') {
        const start = this.take();
        const expression = this.parseExpression(0);
        const close = this.peek();
        if (close.type !== 'interpolation-end') {
          this.fail(
            'unclosed-interpolation',
            `Unclosed interpolation '\\(' opened at line ${start.start.line}, column ${start.start.column}`,
            start.start,
            close.end,
          );
        }
        const end = this.take();
        interpolated = true;
        parts.push(this.node('interpolation-part', start.start, end.end, { expression }));
        continue;
      }
      if (token.type === 'string-end') {
        const end = this.take();
        return this.node('string', open.start, end.end, {
          parts,
          value: interpolated ? null : staticValue,
          staticValue,
          interpolated,
        });
      }
      if (token.type === 'eof') {
        this.fail(
          'unterminated-string',
          `Unterminated double-quoted string opened at line ${open.start.line}, column ${open.start.column}`,
          open.start,
          this.eofToken.end,
        );
      }
      this.fail('unexpected-token', `Unexpected ${tokenLabel(token)} inside string`, token, token);
    }
  }

  private parseIndex(object: JqNode): JqNode {
    const open = this.expectToken('[', 'unclosed-bracket', 'Expected [ for index');
    const first = this.peek();
    if (first.type === ']') {
      const close = this.take();
      return this.node('index', object.start, close.end, { object, index: null });
    }
    if (first.type === ':') {
      this.take();
      let end: JqNode | null = null;
      if (this.peek().type !== ']') end = this.parseExpression(0);
      const close = this.expectToken(']', 'unclosed-bracket', 'Unclosed slice bracket');
      return this.node('slice', object.start, close.end, { object, start: null, end });
    }
    const index = this.parseExpression(0);
    const separator = this.peek();
    if (separator.type === ':') {
      this.take();
      let end: JqNode | null = null;
      if (this.peek().type !== ']') end = this.parseExpression(0);
      const close = this.expectToken(']', 'unclosed-bracket', 'Unclosed slice bracket');
      return this.node('slice', object.start, close.end, { object, start: index, end });
    }
    const close = this.expectToken(']', 'unclosed-bracket', 'Unclosed index bracket');
    return this.node('index', object.start, close.end, { object, index });
  }

  private parseCall(callee: JqNode): JqNode {
    const open = this.take();
    const args: JqNode[] = [];
    if (this.peek().type !== ')') {
      args.push(this.parseExpression(0));
      while (this.peek().type === ';') {
        this.take();
        if (this.peek().type === ')') break;
        args.push(this.parseExpression(0));
      }
    }
    const close = this.expectToken(')', 'unclosed-bracket', 'Unclosed function call');
    return this.node('call', callee.start, close.end, { callee, args });
  }

  private parseObject(): JqNode {
    const open = this.expectToken('{', 'unclosed-bracket', 'Expected { for object construction');
    const entries: Array<Record<string, unknown>> = [];
    if (this.peek().type === '}') {
      const close = this.take();
      return this.node('object', open.start, close.end, { entries });
    }
    for (;;) {
      const keyToken = this.peek();
      let key: JqNode;
      if (keyToken.type === 'identifier') {
        const keyConsumed = this.take();
        key = this.node('literal', keyConsumed, keyConsumed, { kind: 'string', value: keyConsumed.value });
        const afterKey = this.peek();
        if (afterKey.type === ':') {
          this.take();
          const value = this.parseExpression(0, { stopAtComma: true });
          entries.push({ key, value, shorthand: false });
        } else if (afterKey.type === ',' || afterKey.type === '}') {
          const value = this.node('field', keyConsumed.start, keyConsumed.end, {
            name: keyConsumed.value,
            object: null,
          });
          entries.push({ key, value, shorthand: true });
        } else {
          this.fail(
            'expected-colon',
            `Expected ':' after object key ${keyConsumed.value} but found ${tokenLabel(afterKey)}`,
            afterKey,
            afterKey,
          );
        }
      } else if (keyToken.type === 'string-start') {
        key = this.parseStringLiteral();
        this.expectToken(':', 'expected-colon', "Expected ':' after object key");
        const value = this.parseExpression(0, { stopAtComma: true });
        entries.push({ key, value, shorthand: false });
      } else if (keyToken.type === '(') {
        key = this.parseAtom();
        this.expectToken(':', 'expected-colon', "Expected ':' after dynamic object key");
        const value = this.parseExpression(0, { stopAtComma: true });
        entries.push({ key, value, shorthand: false });
      } else {
        this.fail(
          'invalid-object-key',
          `Expected object key identifier, string or (expression), found ${tokenLabel(keyToken)}`,
          keyToken,
          keyToken,
        );
      }
      const separator = this.peek();
      if (separator.type === ',') {
        this.take();
        if (this.peek().type === '}') {
          const close = this.take();
          return this.node('object', open.start, close.end, { entries });
        }
        continue;
      }
      if (separator.type === '}') {
        const close = this.take();
        return this.node('object', open.start, close.end, { entries });
      }
      this.fail('expected-object-separator', `Expected ',' or '}' between object entries but found ${tokenLabel(separator)}`, separator, separator);
    }
  }

  private parseArray(): JqNode {
    const open = this.expectToken('[', 'unclosed-bracket', 'Expected [ for array construction');
    const elements: JqNode[] = [];
    if (this.peek().type === ']') {
      const close = this.take();
      return this.node('array', open.start, close.end, { elements });
    }
    for (;;) {
      elements.push(this.parseExpression(0, { stopAtComma: true }));
      const separator = this.peek();
      if (separator.type === ',') {
        this.take();
        if (this.peek().type === ']') {
          const close = this.take();
          return this.node('array', open.start, close.end, { elements });
        }
        continue;
      }
      if (separator.type === ']') {
        const close = this.take();
        return this.node('array', open.start, close.end, { elements });
      }
      this.fail('expected-array-separator', `Expected ',' or ']' between array elements but found ${tokenLabel(separator)}`, separator, separator);
    }
  }

  private parseIf(): JqNode {
    const start = this.expectKeyword('if');
    const branches: Array<{ condition: JqNode; body: JqNode }> = [];
    let condition = this.parseExpression(0);
    this.expectKeyword('then', 'expected-keyword', "Expected 'then' after if condition");
    let body = this.parseExpression(0);
    branches.push({ condition, body });
    for (;;) {
      const token = this.peek();
      if (token.type !== 'identifier' || token.value !== 'elif') break;
      this.take();
      condition = this.parseExpression(0);
      this.expectKeyword('then', 'expected-keyword', "Expected 'then' after elif condition");
      body = this.parseExpression(0);
      branches.push({ condition, body });
    }
    let alternate: JqNode | null = null;
    const elseToken = this.peek();
    if (elseToken.type === 'identifier' && elseToken.value === 'else') {
      this.take();
      alternate = this.parseExpression(0);
    }
    const end = this.expectKeyword('end', 'expected-keyword', "Expected 'end' to close if expression");
    return this.node('if', start.start, end.end, { branches, alternate });
  }

  private parseTry(): JqNode {
    const start = this.expectKeyword('try');
    const expression = this.parseExpression(0);
    let catchExpression: JqNode | null = null;
    const token = this.peek();
    if (token.type === 'identifier' && token.value === 'catch') {
      this.take();
      catchExpression = this.parseExpression(0);
    }
    return this.node('try', start.start, catchExpression ? catchExpression.end : expression.end, {
      expression,
      catch: catchExpression,
    });
  }

  private parseReduce(foreach: boolean): JqNode {
    const keyword = foreach ? 'foreach' : 'reduce';
    const start = this.expectKeyword(keyword);
    const source = this.parseExpression(0, { noAs: true });
    this.expectKeyword('as', 'invalid-binding', `Expected 'as' after ${keyword} source`);
    const pattern = this.parseBindingPattern();
    const open = this.expectToken('(', 'unclosed-bracket', `Expected '(' after ${keyword} binding`);
    const initial = this.parseExpression(0);
    this.expectToken(';', 'expected-semicolon', `Expected ';' after ${keyword} initial value`);
    const update = this.parseExpression(0);
    let extract: JqNode | null = null;
    if (foreach) {
      this.expectToken(';', 'expected-semicolon', "Expected ';' after foreach update");
      extract = this.parseExpression(0);
    }
    const close = this.expectToken(')', 'unclosed-bracket', `Unclosed ${keyword} parentheses`);
    const variableName =
      pattern.type === 'binding-pattern' && pattern.kind === 'variable' ? (pattern.name as string) : null;
    return this.node(foreach ? 'foreach' : 'reduce', start.start, close.end, {
      source,
      pattern,
      variable: variableName,
      initial,
      update,
      extract,
    });
  }

  private parseDef(): JqNode {
    const start = this.expectKeyword('def');
    const nameToken = this.peek();
    if (nameToken.type !== 'identifier') {
      this.fail('expected-def-name', `Expected function name after def but found ${tokenLabel(nameToken)}`, nameToken, nameToken);
    }
    const name = this.take();
    const params: Array<{ kind: 'filter' | 'variable'; name: string; loc: Span }> = [];
    if (this.peek().type === '(') {
      this.take();
      if (this.peek().type !== ')') {
        for (;;) {
          const parameter = this.peek();
          if (parameter.type === 'variable') {
            const consumed = this.take();
            if (!consumed.name) this.fail('invalid-formal', 'Expected variable parameter name', consumed, consumed.end);
            params.push({ kind: 'variable', name: consumed.name, loc: { start: consumed.start, end: consumed.end } });
          } else if (parameter.type === 'identifier') {
            const consumed = this.take();
            params.push({ kind: 'filter', name: consumed.value, loc: { start: consumed.start, end: consumed.end } });
          } else {
            this.fail('invalid-formal', `Expected function or variable parameter but found ${tokenLabel(parameter)}`, parameter, parameter);
          }
          const separator = this.peek();
          if (separator.type === ';') {
            this.take();
            continue;
          }
          if (separator.type === ')') break;
          this.fail('invalid-formal', "Expected ';' or ')' between def parameters", separator, separator);
        }
      }
      this.expectToken(')', 'invalid-formal', 'Unclosed def parameter list');
    }
    this.expectToken(':', 'expected-colon', "Expected ':' after def name and parameters");
    const body = this.parseExpression(0);
    const separator = this.expectToken(';', 'expected-semicolon', "Expected ';' after def body");
    let continuation: JqNode | null = null;
    const after = this.peek();
    if (after.type !== 'eof' && after.type !== ';') continuation = this.parseExpression(0);
    return this.node('def', start.start, continuation ? continuation.end : separator.end, {
      name: name.value,
      params,
      body,
      continuation,
    });
  }

  private parseLabel(): JqNode {
    const start = this.expectKeyword('label');
    const name = this.expectToken('variable', 'invalid-binding', 'Expected label variable');
    this.expectToken('|', 'expected-pipe', "Expected '|' after label name");
    const body = this.parseExpression(0);
    return this.node('label', start.start, body.end, { name: name.name ?? name.value, body });
  }

  private parseBreak(): JqNode {
    const start = this.expectKeyword('break');
    const name = this.expectToken('variable', 'invalid-binding', 'Expected break label variable');
    return this.node('break', start.start, name.end, { name: name.name ?? name.value });
  }
}
