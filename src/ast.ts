import { QueryValidationError } from "./errors.ts";

export type OperationType = "query" | "mutation" | "subscription";

export type ValueNode =
  | { kind: "Variable"; name: string }
  | { kind: "IntValue"; value: string }
  | { kind: "FloatValue"; value: string }
  | { kind: "StringValue"; value: string }
  | { kind: "BooleanValue"; value: boolean }
  | { kind: "NullValue" }
  | { kind: "EnumValue"; value: string }
  | { kind: "ListValue"; values: ValueNode[] }
  | { kind: "ObjectValue"; fields: Array<{ name: string; value: ValueNode }> };

export interface ArgumentNode {
  kind: "Argument";
  name: string;
  value: ValueNode;
}

export interface DirectiveNode {
  kind: "Directive";
  name: string;
  arguments: ArgumentNode[];
}

export interface FieldNode {
  kind: "Field";
  name: string;
  alias?: string;
  arguments: ArgumentNode[];
  directives: DirectiveNode[];
  selectionSet: SelectionNode[];
}

export interface FragmentSpreadNode {
  kind: "FragmentSpread";
  name: string;
  directives: DirectiveNode[];
}

export interface InlineFragmentNode {
  kind: "InlineFragment";
  typeCondition?: string;
  directives: DirectiveNode[];
  selectionSet: SelectionNode[];
}

export type SelectionNode = FieldNode | FragmentSpreadNode | InlineFragmentNode;

export interface VariableDefinitionNode {
  kind: "VariableDefinition";
  name: string;
  type: string;
  defaultValue?: ValueNode;
  directives: DirectiveNode[];
}

export interface OperationDefinitionNode {
  kind: "OperationDefinition";
  operation: OperationType;
  name?: string;
  variableDefinitions: VariableDefinitionNode[];
  directives: DirectiveNode[];
  selectionSet: SelectionNode[];
}

export interface FragmentDefinitionNode {
  kind: "FragmentDefinition";
  name: string;
  typeCondition: string;
  directives: DirectiveNode[];
  selectionSet: SelectionNode[];
}

export interface QueryDocument {
  kind: "Document";
  definitions: Array<OperationDefinitionNode | FragmentDefinitionNode>;
}

export interface NormalizedQuery {
  operation: OperationType;
  name?: string;
  variableDefinitions: VariableDefinitionNode[];
  selections: FieldNode[];
}

interface Token {
  kind: "Name" | "Int" | "Float" | "String" | "Punct" | "EOF";
  value: string;
  index: number;
}

const PUNCTUATORS = new Set(["!", "$", "&", "(", ")", ":", "=", "@", "[", "]", "{", "|", "}"]);

class Lexer {
  private readonly source: string;
  private index = 0;

  constructor(source: string) {
    this.source = source;
  }

  next(): Token {
    this.skipIgnored();
    const start = this.index;
    if (start >= this.source.length) {
      return { kind: "EOF", value: "", index: start };
    }

    const char = this.source[start];
    if (PUNCTUATORS.has(char)) {
      this.index += 1;
      return { kind: "Punct", value: char, index: start };
    }

    if (this.source.startsWith("...", start)) {
      this.index += 3;
      return { kind: "Punct", value: "...", index: start };
    }

    if (char === '"') {
      return this.readString();
    }

    if (char === "-" || isDigit(char)) {
      return this.readNumber();
    }

    if (isNameStart(char)) {
      this.index += 1;
      while (this.index < this.source.length && isNameContinue(this.source[this.index])) {
        this.index += 1;
      }
      return { kind: "Name", value: this.source.slice(start, this.index), index: start };
    }

    throw new QueryValidationError(`Unexpected character ${JSON.stringify(char)} at offset ${start}.`);
  }

  private skipIgnored(): void {
    while (this.index < this.source.length) {
      const char = this.source[this.index];
      if (char === "\ufeff" || char === "," || char === " " || char === "\t" || char === "\n" || char === "\r") {
        this.index += 1;
        continue;
      }
      if (char === "#") {
        this.index += 1;
        while (this.index < this.source.length && this.source[this.index] !== "\n") {
          this.index += 1;
        }
        continue;
      }
      break;
    }
  }

  private readString(): Token {
    const start = this.index;
    this.index += 1;
    let value = "";
    while (this.index < this.source.length) {
      const char = this.source[this.index];
      if (char === '"') {
        this.index += 1;
        return { kind: "String", value, index: start };
      }
      if (char === "\\") {
        this.index += 1;
        if (this.index >= this.source.length) {
          break;
        }
        const escaped = this.source[this.index];
        const escapes: Record<string, string> = {
          '"': '"',
          "\\": "\\",
          "/": "/",
          b: "\b",
          f: "\f",
          n: "\n",
          r: "\r",
          t: "\t",
        };
        if (escaped === "u") {
          const hex = this.source.slice(this.index + 1, this.index + 5);
          if (!/^[0-9a-fA-F]{4}$/.test(hex)) {
            throw new QueryValidationError(`Invalid unicode escape at offset ${this.index - 1}.`);
          }
          value += String.fromCharCode(Number.parseInt(hex, 16));
          this.index += 5;
          continue;
        }
        if (!(escaped in escapes)) {
          throw new QueryValidationError(`Invalid escape sequence \\${escaped} at offset ${this.index - 1}.`);
        }
        value += escapes[escaped];
        this.index += 1;
        continue;
      }
      if (char === "\n" || char === "\r") {
        throw new QueryValidationError(`Unterminated string starting at offset ${start}.`);
      }
      value += char;
      this.index += 1;
    }
    throw new QueryValidationError(`Unterminated string starting at offset ${start}.`);
  }

  private readNumber(): Token {
    const start = this.index;
    if (this.source[this.index] === "-") {
      this.index += 1;
    }
    while (this.index < this.source.length && isDigit(this.source[this.index])) {
      this.index += 1;
    }
    let kind: "Int" | "Float" = "Int";
    if (this.source[this.index] === ".") {
      kind = "Float";
      this.index += 1;
      while (this.index < this.source.length && isDigit(this.source[this.index])) {
        this.index += 1;
      }
    }
    if (this.source[this.index] === "e" || this.source[this.index] === "E") {
      kind = "Float";
      this.index += 1;
      if (this.source[this.index] === "+" || this.source[this.index] === "-") {
        this.index += 1;
      }
      while (this.index < this.source.length && isDigit(this.source[this.index])) {
        this.index += 1;
      }
    }
    return { kind, value: this.source.slice(start, this.index), index: start };
  }
}

class Parser {
  private readonly lexer: Lexer;
  private token: Token;

  constructor(source: string) {
    this.lexer = new Lexer(source);
    this.token = this.lexer.next();
  }

  parseDocument(): QueryDocument {
    const definitions: Array<OperationDefinitionNode | FragmentDefinitionNode> = [];
    if (this.peekPunct("{")) {
      definitions.push({
        kind: "OperationDefinition",
        operation: "query",
        variableDefinitions: [],
        directives: [],
        selectionSet: this.parseSelectionSet(),
      });
    } else {
      while (this.token.kind !== "EOF") {
        if (this.peekName("fragment")) {
          definitions.push(this.parseFragmentDefinition());
        } else if (this.peekName("query") || this.peekName("mutation") || this.peekName("subscription")) {
          definitions.push(this.parseOperation());
        } else {
          this.fail(`Expected an operation or fragment definition, found ${describeToken(this.token)}.`);
        }
      }
    }
    if (definitions.length === 0) {
      throw new QueryValidationError("The query document is empty.");
    }
    return { kind: "Document", definitions };
  }

  parseSelectionOnly(): FieldNode[] {
    const selections = this.parseSelectionSet();
    if (this.token.kind !== "EOF") {
      this.fail(`Unexpected token ${describeToken(this.token)} after selection set.`);
    }
    return assertOnlyFields(selections);
  }

  private parseOperation(): OperationDefinitionNode {
    const operationToken = this.expectKind("Name");
    const operation = operationToken.value as OperationType;
    const name = this.token.kind === "Name" ? this.expectKind("Name").value : undefined;
    const variableDefinitions: VariableDefinitionNode[] = [];
    if (this.peekPunct("(")) {
      this.expectPunct("(");
      while (!this.peekPunct(")")) {
        this.expectPunct("$");
        const variableName = this.expectKind("Name").value;
        this.expectPunct(":");
        const type = this.parseTypeReference();
        let defaultValue: ValueNode | undefined;
        if (this.peekPunct("=")) {
          this.expectPunct("=");
          defaultValue = this.parseValue();
        }
        const directives = this.parseDirectives();
        variableDefinitions.push({
          kind: "VariableDefinition",
          name: variableName,
          type,
          defaultValue,
          directives,
        });
      }
      this.expectPunct(")");
    }
    const directives = this.parseDirectives();
    const selectionSet = this.parseSelectionSet();
    return {
      kind: "OperationDefinition",
      operation,
      name,
      variableDefinitions,
      directives,
      selectionSet,
    };
  }

  private parseFragmentDefinition(): FragmentDefinitionNode {
    this.expectName("fragment");
    const name = this.expectKind("Name").value;
    if (name === "on") {
      this.fail('A fragment cannot be named "on".');
    }
    this.expectName("on");
    const typeCondition = this.expectKind("Name").value;
    const directives = this.parseDirectives();
    const selectionSet = this.parseSelectionSet();
    return { kind: "FragmentDefinition", name, typeCondition, directives, selectionSet };
  }

  private parseSelectionSet(): SelectionNode[] {
    this.expectPunct("{");
    const selections: SelectionNode[] = [];
    while (!this.peekPunct("}")) {
      if (this.token.kind === "EOF") {
        this.fail("Unterminated selection set.");
      }
      selections.push(this.parseSelection());
    }
    this.expectPunct("}");
    if (selections.length === 0) {
      this.fail("Selection sets cannot be empty.");
    }
    return selections;
  }

  private parseSelection(): SelectionNode {
    if (this.peekPunct("...")) {
      this.expectPunct("...");
      if (this.peekName("on")) {
        this.expectName("on");
        const typeCondition = this.expectKind("Name").value;
        const directives = this.parseDirectives();
        return {
          kind: "InlineFragment",
          typeCondition,
          directives,
          selectionSet: this.parseSelectionSet(),
        };
      }
      if (this.peekPunct("{")) {
        return {
          kind: "InlineFragment",
          directives: [],
          selectionSet: this.parseSelectionSet(),
        };
      }
      const name = this.expectKind("Name").value;
      const directives = this.parseDirectives();
      return { kind: "FragmentSpread", name, directives };
    }

    let name = this.expectKind("Name").value;
    let alias: string | undefined;
    if (this.peekPunct(":")) {
      this.expectPunct(":");
      alias = name;
      name = this.expectKind("Name").value;
    }
    const args = this.parseArguments();
    const directives = this.parseDirectives();
    const selectionSet = this.peekPunct("{") ? this.parseSelectionSet() : [];
    return { kind: "Field", name, alias, arguments: args, directives, selectionSet };
  }

  private parseArguments(): ArgumentNode[] {
    const args: ArgumentNode[] = [];
    if (!this.peekPunct("(")) {
      return args;
    }
    this.expectPunct("(");
    while (!this.peekPunct(")")) {
      const name = this.expectKind("Name").value;
      this.expectPunct(":");
      args.push({ kind: "Argument", name, value: this.parseValue() });
    }
    this.expectPunct(")");
    return args;
  }

  private parseDirectives(): DirectiveNode[] {
    const directives: DirectiveNode[] = [];
    while (this.peekPunct("@")) {
      this.expectPunct("@");
      const name = this.expectKind("Name").value;
      directives.push({ kind: "Directive", name, arguments: this.parseArguments() });
    }
    return directives;
  }

  private parseValue(): ValueNode {
    if (this.peekPunct("$")) {
      this.expectPunct("$");
      return { kind: "Variable", name: this.expectKind("Name").value };
    }
    if (this.peekPunct("[")) {
      this.expectPunct("[");
      const values: ValueNode[] = [];
      while (!this.peekPunct("]")) {
        values.push(this.parseValue());
      }
      this.expectPunct("]");
      return { kind: "ListValue", values };
    }
    if (this.peekPunct("{")) {
      this.expectPunct("{");
      const fields: Array<{ name: string; value: ValueNode }> = [];
      while (!this.peekPunct("}")) {
        const name = this.expectKind("Name").value;
        this.expectPunct(":");
        fields.push({ name, value: this.parseValue() });
      }
      this.expectPunct("}");
      return { kind: "ObjectValue", fields };
    }
    if (this.token.kind === "String") {
      return { kind: "StringValue", value: this.expectKind("String").value };
    }
    if (this.token.kind === "Int") {
      return { kind: "IntValue", value: this.expectKind("Int").value };
    }
    if (this.token.kind === "Float") {
      return { kind: "FloatValue", value: this.expectKind("Float").value };
    }
    if (this.token.kind === "Name") {
      const value = this.expectKind("Name").value;
      if (value === "true" || value === "false") {
        return { kind: "BooleanValue", value: value === "true" };
      }
      if (value === "null") {
        return { kind: "NullValue" };
      }
      return { kind: "EnumValue", value };
    }
    this.fail(`Expected a value, found ${describeToken(this.token)}.`);
  }

  private parseTypeReference(): string {
    let type: string;
    if (this.peekPunct("[")) {
      this.expectPunct("[");
      type = `[${this.parseTypeReference()}]`;
      this.expectPunct("]");
    } else {
      type = this.expectKind("Name").value;
    }
    if (this.peekPunct("!")) {
      this.expectPunct("!");
      type += "!";
    }
    return type;
  }

  private peekPunct(value: string): boolean {
    return this.token.kind === "Punct" && this.token.value === value;
  }

  private peekName(value: string): boolean {
    return this.token.kind === "Name" && this.token.value === value;
  }

  private expectPunct(value: string): Token {
    if (!this.peekPunct(value)) {
      this.fail(`Expected "${value}", found ${describeToken(this.token)}.`);
    }
    const token = this.token;
    this.token = this.lexer.next();
    return token;
  }

  private expectName(value: string): Token {
    if (!this.peekName(value)) {
      this.fail(`Expected "${value}", found ${describeToken(this.token)}.`);
    }
    return this.expectKind("Name");
  }

  private expectKind(kind: Token["kind"]): Token {
    if (this.token.kind !== kind) {
      this.fail(`Expected ${kind}, found ${describeToken(this.token)}.`);
    }
    const token = this.token;
    this.token = this.lexer.next();
    return token;
  }

  private fail(message: string): never {
    throw new QueryValidationError(`${message} (at offset ${this.token.index})`);
  }
}

function describeToken(token: Token): string {
  if (token.kind === "EOF") {
    return "end of input";
  }
  return `${token.kind} ${JSON.stringify(token.value)}`;
}

function isDigit(char: string | undefined): boolean {
  return char !== undefined && char >= "0" && char <= "9";
}

function isNameStart(char: string | undefined): boolean {
  return char !== undefined && ((char >= "A" && char <= "Z") || (char >= "a" && char <= "z") || char === "_");
}

function isNameContinue(char: string | undefined): boolean {
  return isNameStart(char) || isDigit(char);
}

export function parse<T extends QueryDocument | FieldNode[]>(source: string): T {
  const parser = new Parser(source);
  return parser.parseDocument() as T;
}

export function parseQuery(source: string): QueryDocument {
  return new Parser(source).parseDocument();
}

export function parseSelectionSet(source: string): FieldNode[] {
  const wrapped = source.trim().startsWith("{") ? source : `{ ${source} }`;
  return new Parser(wrapped).parseSelectionOnly();
}

export function responseKey(field: FieldNode): string {
  return field.alias ?? field.name;
}

export function cloneField(field: FieldNode, selectionSet: SelectionNode[] = field.selectionSet): FieldNode {
  return {
    kind: "Field",
    name: field.name,
    alias: field.alias,
    arguments: field.arguments,
    directives: field.directives,
    selectionSet,
  };
}

export function cloneSelections(selections: readonly SelectionNode[]): SelectionNode[] {
  return selections.map((selection) => {
    if (selection.kind === "Field") {
      return cloneField(selection, cloneSelections(selection.selectionSet));
    }
    if (selection.kind === "InlineFragment") {
      return {
        kind: "InlineFragment",
        typeCondition: selection.typeCondition,
        directives: selection.directives,
        selectionSet: cloneSelections(selection.selectionSet),
      };
    }
    return {
      kind: "FragmentSpread",
      name: selection.name,
      directives: selection.directives,
    };
  });
}

function assertOnlyFields(selections: SelectionNode[]): FieldNode[] {
  return selections.map((selection) => {
    if (selection.kind !== "Field") {
      throw new QueryValidationError("Fragment spreads are not allowed in field directive selections.");
    }
    return selection;
  });
}

function valueSignature(value: ValueNode): string {
  switch (value.kind) {
    case "Variable":
      return `$${value.name}`;
    case "IntValue":
    case "FloatValue":
      return value.value;
    case "StringValue":
      return JSON.stringify(value.value);
    case "BooleanValue":
      return String(value.value);
    case "NullValue":
      return "null";
    case "EnumValue":
      return value.value;
    case "ListValue":
      return `[${value.values.map(valueSignature).join(",")}]`;
    case "ObjectValue":
      return `{${value.fields.map((field) => `${field.name}:${valueSignature(field.value)}`).join(",")}}`;
  }
}

export function fieldIdentity(field: FieldNode): string {
  const args = [...field.arguments]
    .sort((left, right) => left.name.localeCompare(right.name))
    .map((argument) => `${argument.name}:${valueSignature(argument.value)}`)
    .join(",");
  const directives = [...field.directives]
    .sort((left, right) => left.name.localeCompare(right.name))
    .map((directive) => `@${directive.name}`)
    .join("");
  return `${field.name}(${args})${directives}`;
}

export function mergeFieldSelections(fields: readonly FieldNode[]): FieldNode[] {
  const merged = new Map<string, FieldNode>();
  for (const field of fields) {
    const key = responseKey(field);
    const existing = merged.get(key);
    if (!existing) {
      merged.set(key, cloneField(field, cloneSelections(field.selectionSet)));
      continue;
    }
    if (fieldIdentity(existing) !== fieldIdentity(field)) {
      throw new QueryValidationError(
        `Response key "${key}" is requested with conflicting fields (${fieldIdentity(existing)} and ${fieldIdentity(field)}).`,
      );
    }
    const nested = mergeSelections([...existing.selectionSet, ...field.selectionSet]);
    existing.selectionSet = nested;
  }
  return [...merged.values()];
}

export function mergeSelections(selections: readonly SelectionNode[]): FieldNode[] {
  const fields: FieldNode[] = [];
  for (const selection of selections) {
    if (selection.kind === "Field") {
      fields.push(selection);
      continue;
    }
    if (selection.kind === "InlineFragment") {
      fields.push(...mergeSelections(selection.selectionSet));
      continue;
    }
    throw new QueryValidationError(
      `Fragment spread "${selection.name}" was not expanded before merging selections.`,
    );
  }
  return mergeFieldSelections(fields);
}

export function mergeFieldIntoList(target: FieldNode[], field: FieldNode): FieldNode {
  const key = responseKey(field);
  const existing = target.find((candidate) => responseKey(candidate) === key);
  if (!existing) {
    const copy = cloneField(field, cloneSelections(field.selectionSet));
    target.push(copy);
    return copy;
  }
  if (fieldIdentity(existing) !== fieldIdentity(field)) {
    throw new QueryValidationError(
      `Response key "${key}" is requested with conflicting fields (${fieldIdentity(existing)} and ${fieldIdentity(field)}).`,
    );
  }
  existing.selectionSet = mergeSelections([...existing.selectionSet, ...field.selectionSet]);
  return existing;
}

export function expandSelections(
  selections: readonly SelectionNode[],
  fragments: ReadonlyMap<string, FragmentDefinitionNode>,
  stack: string[] = [],
): FieldNode[] {
  const expanded: FieldNode[] = [];
  for (const selection of selections) {
    if (selection.kind === "Field") {
      expanded.push(
        cloneField(selection, expandSelections(selection.selectionSet, fragments, stack)),
      );
      continue;
    }
    if (selection.kind === "InlineFragment") {
      expanded.push(...expandSelections(selection.selectionSet, fragments, stack));
      continue;
    }
    if (stack.includes(selection.name)) {
      throw new QueryValidationError(`Cyclic fragment reference: ${[...stack, selection.name].join(" -> ")}.`);
    }
    const fragment = fragments.get(selection.name);
    if (!fragment) {
      throw new QueryValidationError(`Unknown fragment "${selection.name}".`);
    }
    expanded.push(...expandSelections(fragment.selectionSet, fragments, [...stack, selection.name]));
  }
  return mergeFieldSelections(expanded);
}

export function normalizeQuery(
  document: QueryDocument,
  operationName?: string,
): NormalizedQuery {
  const fragments = new Map<string, FragmentDefinitionNode>();
  const operations: OperationDefinitionNode[] = [];
  for (const definition of document.definitions) {
    if (definition.kind === "FragmentDefinition") {
      if (fragments.has(definition.name)) {
        throw new QueryValidationError(`Duplicate fragment definition "${definition.name}".`);
      }
      fragments.set(definition.name, definition);
    } else {
      operations.push(definition);
    }
  }

  let operation: OperationDefinitionNode | undefined;
  if (operationName !== undefined) {
    operation = operations.find((candidate) => candidate.name === operationName);
    if (!operation) {
      throw new QueryValidationError(`Operation "${operationName}" was not found.`);
    }
  } else if (operations.length === 1) {
    operation = operations[0];
  } else if (operations.length === 0) {
    throw new QueryValidationError("The query document contains no operation.");
  } else {
    throw new QueryValidationError("The query document contains multiple operations; an operationName is required.");
  }

  if (operation.operation !== "query") {
    throw new QueryValidationError(`Only query operations are supported, received "${operation.operation}".`);
  }

  return {
    operation: operation.operation,
    name: operation.name,
    variableDefinitions: operation.variableDefinitions,
    selections: expandSelections(operation.selectionSet, fragments),
  };
}

export function renderValue(value: ValueNode): string {
  switch (value.kind) {
    case "Variable":
      return `$${value.name}`;
    case "IntValue":
    case "FloatValue":
      return value.value;
    case "StringValue":
      return JSON.stringify(value.value);
    case "BooleanValue":
      return String(value.value);
    case "NullValue":
      return "null";
    case "EnumValue":
      return value.value;
    case "ListValue":
      return `[${value.values.map(renderValue).join(", ")}]`;
    case "ObjectValue":
      return `{ ${value.fields.map((field) => `${field.name}: ${renderValue(field.value)}`).join(", ")} }`;
  }
}

export function renderArguments(argumentsList: readonly ArgumentNode[]): string {
  if (argumentsList.length === 0) {
    return "";
  }
  return `(${argumentsList.map((argument) => `${argument.name}: ${renderValue(argument.value)}`).join(", ")})`;
}

export function renderDirectives(directives: readonly DirectiveNode[]): string {
  return directives
    .map((directive) => `@${directive.name}${renderArguments(directive.arguments)}`)
    .join(" ");
}

export function renderField(field: FieldNode): string {
  const alias = field.alias ? `${field.alias}: ` : "";
  const directives = renderDirectives(field.directives);
  const suffix = directives ? ` ${directives}` : "";
  const selection =
    field.selectionSet.length === 0
      ? ""
      : ` { ${renderSelectionSet(field.selectionSet)} }`;
  return `${alias}${field.name}${renderArguments(field.arguments)}${suffix}${selection}`;
}

export function renderSelectionSet(selections: readonly SelectionNode[]): string {
  return selections
    .map((selection) => {
      if (selection.kind === "Field") {
        return renderField(selection);
      }
      if (selection.kind === "InlineFragment") {
        const condition = selection.typeCondition ? ` on ${selection.typeCondition}` : "";
        return `...${condition} { ${renderSelectionSet(selection.selectionSet)} }`;
      }
      return `...${selection.name}`;
    })
    .join(" ");
}

export function resolveValue(value: ValueNode, variables: Readonly<Record<string, unknown>>): unknown {
  switch (value.kind) {
    case "Variable":
      return variables[value.name];
    case "IntValue":
    case "FloatValue":
      return Number(value.value);
    case "StringValue":
      return value.value;
    case "BooleanValue":
      return value.value;
    case "NullValue":
      return null;
    case "EnumValue":
      return value.value;
    case "ListValue":
      return value.values.map((entry) => resolveValue(entry, variables));
    case "ObjectValue": {
      const result: Record<string, unknown> = {};
      for (const field of value.fields) {
        result[field.name] = resolveValue(field.value, variables);
      }
      return result;
    }
  }
}

export function resolveArguments(
  argumentsList: readonly ArgumentNode[],
  variables: Readonly<Record<string, unknown>>,
): Record<string, unknown> {
  const result: Record<string, unknown> = {};
  for (const argument of argumentsList) {
    result[argument.name] = resolveValue(argument.value, variables);
  }
  return result;
}

export function namedType(typeReference: string): string {
  return typeReference.replace(/[\[\]!]/g, "");
}

export function isListType(typeReference: string): boolean {
  return typeReference.replace(/!/g, "").startsWith("[");
}

export function selectionPaths(selections: readonly SelectionNode[], prefix: string[] = []): string[][] {
  const paths: string[][] = [];
  for (const selection of selections) {
    if (selection.kind !== "Field") {
      continue;
    }
    const path = [...prefix, selection.name];
    paths.push(path);
    if (selection.selectionSet.length > 0) {
      paths.push(...selectionPaths(selection.selectionSet, path));
    }
  }
  return paths;
}

export function selectionLeaves(selections: readonly FieldNode[], prefix: string[] = []): Array<{ path: string[]; field: FieldNode }> {
  const leaves: Array<{ path: string[]; field: FieldNode }> = [];
  for (const field of selections) {
    const path = [...prefix, field.name];
    if (field.selectionSet.length === 0) {
      leaves.push({ path, field });
    } else {
      const children = field.selectionSet.filter((selection): selection is FieldNode => selection.kind === "Field");
      leaves.push(...selectionLeaves(children, path));
    }
  }
  return leaves;
}
