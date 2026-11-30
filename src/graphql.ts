import { GateError } from './errors.ts';

/**
 * 仅实现安全门禁所需的 GraphQL 语法子集：
 * 操作定义（query/mutation/subscription）、变量定义、选择集、片段。
 * 不依赖任何第三方库；字符串/块字符串/注释会被正确跳过，避免被注释投毒。
 */

export type OperationType = 'query' | 'mutation' | 'subscription';

export type VariableTypeNode =
  | { kind: 'NamedType'; name: string }
  | { kind: 'NonNullType'; ofType: VariableTypeNode }
  | { kind: 'ListType'; ofType: VariableTypeNode };

export interface VariableDefinition {
  name: string;
  type: VariableTypeNode;
}

export interface ParsedOperation {
  type: OperationType;
  name?: string;
  variableDefinitions: VariableDefinition[];
  /** 顶层选择集字段名（不含内联片段/片段展开）。 */
  rootFieldNames: string[];
  /** 选择集字段总数（含嵌套），作为默认复杂度。 */
  fieldCount: number;
}

export interface ParsedDocument {
  operations: ParsedOperation[];
}

interface Token {
  kind: 'name' | 'punctuator' | 'int' | 'float' | 'string';
  value: string;
}

const PUNCTUATORS = ['...', '!', '$', '(', ')', ':', '=', '@', '[', ']', '{', '}', '|'];

function isNameStart(code: number): boolean {
  return (
    (code >= 65 && code <= 90) ||
    (code >= 97 && code <= 122) ||
    code === 95
  );
}

function isNameContinue(code: number): boolean {
  return isNameStart(code) || (code >= 48 && code <= 57);
}

class Lexer {
  private pos = 0;
  private readonly source: string;

  constructor(source: string) {
    this.source = source;
  }

  private error(message: string): never {
    throw new GateError('GRAPHQL_SYNTAX_ERROR', `GraphQL syntax error: ${message}`);
  }

  private skipIgnored(): void {
    for (;;) {
      const code = this.source.charCodeAt(this.pos);
      if (code === 9 || code === 10 || code === 13 || code === 32 || code === 44) {
        this.pos += 1;
      } else if (code === 35) {
        this.pos += 1;
        while (
          this.pos < this.source.length &&
          this.source.charCodeAt(this.pos) !== 10 &&
          this.source.charCodeAt(this.pos) !== 13
        ) {
          this.pos += 1;
        }
      } else {
        return;
      }
    }
  }

  next(): Token | null {
    this.skipIgnored();
    if (this.pos >= this.source.length) {
      return null;
    }
    const code = this.source.charCodeAt(this.pos);

    if (code === 34) {
      return this.readString();
    }
    if (isNameStart(code)) {
      const start = this.pos;
      this.pos += 1;
      while (
        this.pos < this.source.length &&
        isNameContinue(this.source.charCodeAt(this.pos))
      ) {
        this.pos += 1;
      }
      return { kind: 'name', value: this.source.slice(start, this.pos) };
    }
    if (code === 45 || (code >= 48 && code <= 57)) {
      return this.readNumber();
    }
    for (const punctuator of PUNCTUATORS) {
      if (this.source.startsWith(punctuator, this.pos)) {
        this.pos += punctuator.length;
        return { kind: 'punctuator', value: punctuator };
      }
    }
    this.error(`unexpected character ${JSON.stringify(this.source[this.pos])}`);
  }

  private readString(): Token {
    if (this.source.startsWith('"""', this.pos)) {
      this.pos += 3;
      while (this.pos < this.source.length) {
        if (this.source.startsWith('"""', this.pos)) {
          this.pos += 3;
          return { kind: 'string', value: '' };
        }
        if (this.source[this.pos] === '\\') {
          this.pos += 2;
        } else {
          this.pos += 1;
        }
      }
      this.error('unterminated block string');
    }
    this.pos += 1;
    while (this.pos < this.source.length) {
      const ch = this.source[this.pos];
      if (ch === '\\') {
        this.pos += 2;
        continue;
      }
      if (ch === '"') {
        this.pos += 1;
        return { kind: 'string', value: '' };
      }
      if (ch === '\n' || ch === '\r') {
        this.error('unterminated string');
      }
      this.pos += 1;
    }
    this.error('unterminated string');
  }

  private readNumber(): Token {
    const start = this.pos;
    let isFloat = false;
    if (this.source[this.pos] === '-') {
      this.pos += 1;
    }
    while (this.pos < this.source.length && /[0-9]/.test(this.source[this.pos])) {
      this.pos += 1;
    }
    if (this.source[this.pos] === '.') {
      isFloat = true;
      this.pos += 1;
      while (this.pos < this.source.length && /[0-9]/.test(this.source[this.pos])) {
        this.pos += 1;
      }
    }
    if (this.source[this.pos] === 'e' || this.source[this.pos] === 'E') {
      isFloat = true;
      this.pos += 1;
      if (this.source[this.pos] === '+' || this.source[this.pos] === '-') {
        this.pos += 1;
      }
      while (this.pos < this.source.length && /[0-9]/.test(this.source[this.pos])) {
        this.pos += 1;
      }
    }
    return { kind: isFloat ? 'float' : 'int', value: this.source.slice(start, this.pos) };
  }
}

class Parser {
  private readonly lexer: Lexer;
  private lookahead: Token | null;

  constructor(source: string) {
    this.lexer = new Lexer(source);
    this.lookahead = this.lexer.next();
  }

  private error(message: string): never {
    throw new GateError('GRAPHQL_SYNTAX_ERROR', `GraphQL syntax error: ${message}`);
  }

  private advance(): Token {
    const token = this.lookahead;
    if (token === null) {
      this.error('unexpected end of document');
    }
    this.lookahead = this.lexer.next();
    return token;
  }

  private expectPunctuator(value: string): Token {
    const token = this.advance();
    if (token.kind !== 'punctuator' || token.value !== value) {
      this.error(`expected "${value}" but found ${JSON.stringify(token.value)}`);
    }
    return token;
  }

  private expectName(value?: string): Token {
    const token = this.advance();
    if (token.kind !== 'name' || (value !== undefined && token.value !== value)) {
      this.error(
        value !== undefined
          ? `expected name "${value}" but found ${JSON.stringify(token.value)}`
          : `expected name but found ${JSON.stringify(token.value)}`,
      );
    }
    return token;
  }

  private isPunctuator(value: string): boolean {
    const token = this.lookahead;
    return token !== null && token.kind === 'punctuator' && token.value === value;
  }

  private isName(value?: string): boolean {
    const token = this.lookahead;
    if (token === null || token.kind !== 'name') {
      return false;
    }
    return value === undefined || token.value === value;
  }

  parseDocument(): ParsedDocument {
    const operations: ParsedOperation[] = [];
    while (this.lookahead !== null) {
      if (this.isPunctuator('{')) {
        operations.push(this.parseOperation('query'));
      } else if (
        this.isName('query') ||
        this.isName('mutation') ||
        this.isName('subscription')
      ) {
        const type = this.advance().value as OperationType;
        operations.push(this.parseOperation(type));
      } else if (this.isName('fragment')) {
        this.parseFragmentDefinition();
      } else {
        this.error(`unexpected token ${JSON.stringify(this.advance().value)} at document root`);
      }
    }
    if (operations.length === 0) {
      this.error('document contains no operation');
    }
    return { operations };
  }

  private parseOperation(type: OperationType): ParsedOperation {
    let name: string | undefined;
    if (this.isName()) {
      name = this.advance().value;
    }
    const variableDefinitions: VariableDefinition[] = [];
    if (this.isPunctuator('(')) {
      this.expectPunctuator('(');
      do {
        variableDefinitions.push(this.parseVariableDefinition());
      } while (this.isPunctuator('$'));
      this.expectPunctuator(')');
    }
    while (this.isPunctuator('@')) {
      this.skipDirective();
    }
    const selection = this.parseSelectionSet();
    return {
      type,
      name,
      variableDefinitions,
      rootFieldNames: selection.rootFieldNames,
      fieldCount: selection.fieldCount,
    };
  }

  private parseVariableDefinition(): VariableDefinition {
    this.expectPunctuator('$');
    const name = this.expectName().value;
    this.expectPunctuator(':');
    const type = this.parseType();
    if (this.isPunctuator('=')) {
      this.advance();
      this.skipValue();
    }
    while (this.isPunctuator('@')) {
      this.skipDirective();
    }
    return { name, type };
  }

  private parseType(): VariableTypeNode {
    let type: VariableTypeNode;
    if (this.isPunctuator('[')) {
      this.advance();
      type = { kind: 'ListType', ofType: this.parseType() };
      this.expectPunctuator(']');
    } else {
      type = { kind: 'NamedType', name: this.expectName().value };
    }
    if (this.isPunctuator('!')) {
      this.advance();
      type = { kind: 'NonNullType', ofType: type };
    }
    return type;
  }

  private parseSelectionSet(): { rootFieldNames: string[]; fieldCount: number } {
    this.expectPunctuator('{');
    const rootFieldNames: string[] = [];
    let fieldCount = 0;
    while (!this.isPunctuator('}')) {
      if (this.isPunctuator('...')) {
        this.advance();
        if (this.isName('on')) {
          this.advance();
          this.expectName();
          while (this.isPunctuator('@')) {
            this.skipDirective();
          }
          const nested = this.parseSelectionSet();
          fieldCount += nested.fieldCount;
        } else if (this.isName()) {
          this.advance();
          while (this.isPunctuator('@')) {
            this.skipDirective();
          }
        } else if (this.isPunctuator('{')) {
          const nested = this.parseSelectionSet();
          fieldCount += nested.fieldCount;
        } else {
          this.error('invalid fragment spread');
        }
      } else {
        const fieldName = this.expectName().value;
        fieldCount += 1;
        rootFieldNames.push(fieldName);
        if (this.isPunctuator(':')) {
          this.advance();
          this.expectName();
        }
        if (this.isPunctuator('(')) {
          this.skipArguments();
        }
        while (this.isPunctuator('@')) {
          this.skipDirective();
        }
        if (this.isPunctuator('{')) {
          const nested = this.parseSelectionSet();
          fieldCount += nested.fieldCount;
        }
      }
    }
    this.expectPunctuator('}');
    return { rootFieldNames, fieldCount };
  }

  private parseFragmentDefinition(): void {
    this.expectName('fragment');
    this.expectName();
    this.expectName('on');
    this.expectName();
    while (this.isPunctuator('@')) {
      this.skipDirective();
    }
    this.parseSelectionSet();
  }

  private skipArguments(): void {
    this.expectPunctuator('(');
    while (!this.isPunctuator(')')) {
      this.expectName();
      this.expectPunctuator(':');
      this.skipValue();
    }
    this.expectPunctuator(')');
  }

  private skipDirective(): void {
    this.expectPunctuator('@');
    this.expectName();
    if (this.isPunctuator('(')) {
      this.skipArguments();
    }
  }

  private skipValue(): void {
    const token = this.advance();
    switch (token.kind) {
      case 'int':
      case 'float':
      case 'string':
      case 'name':
        return;
      default:
        if (token.value === '[') {
          while (!this.isPunctuator(']')) {
            this.skipValue();
          }
          this.expectPunctuator(']');
        } else if (token.value === '{') {
          while (!this.isPunctuator('}')) {
            this.expectName();
            this.expectPunctuator(':');
            this.skipValue();
          }
          this.expectPunctuator('}');
        } else if (token.value === '$') {
          this.expectName();
        } else {
          this.error(`unexpected value token ${JSON.stringify(token.value)}`);
        }
    }
  }
}

/** 解析 GraphQL 文档，失败统一抛 `GRAPHQL_SYNTAX_ERROR`。 */
export function parseGraphQL(source: string): ParsedDocument {
  if (typeof source !== 'string' || source.trim().length === 0) {
    throw new GateError('BAD_REQUEST', 'GraphQL query must be a non-empty string');
  }
  return new Parser(source).parseDocument();
}
