/**
 * Security analysis pass.
 *
 * Two cooperating passes run over the parsed AST:
 *
 * 1. {@link SecurityAnalyzer.syntaxScan} — an order-independent recursive
 *    walk that blocks escape primitives: `eval`/`Function`/`AsyncFunction`/
 *    `GeneratorFunction`, dynamic `import()`, `with`, `Proxy`/`Reflect`,
 *    sensitive host globals, `Symbol.unscopables`, `arguments.callee` and
 *    the `*.constructor.constructor` Function-constructor chain.
 *
 * 2. {@link SecurityAnalyzer.dataflow} — a small abstract interpreter with
 *    lexical scopes, constant folding through assignments, alias propagation
 *    and taint tracking from function parameters / untrusted objects. It
 *    models computed writes (`a[k1][k2] = v`), destructuring targets,
 *    `Object.assign`, object spread and `for...in` deep-merge loops, and
 *    reports prototype-pollution paths with resolved keys such as
 *    `__proto__`/`prototype`/`constructor` reconstructed via concatenation,
 *    templates, Unicode escapes or `Array#join`.
 */

import type {
  ArrayExpressionNode,
  ArrowFunctionNode,
  AssignmentExpressionNode,
  AstNode,
  BlockStatementNode,
  ExpressionNode,
  FunctionDeclarationNode,
  FunctionExpressionNode,
  MemberExpressionNode,
  ObjectExpressionNode,
  PatternNode,
  ProgramNode,
  Span,
  StatementNode,
  VariableDeclarationNode,
} from './ast.ts';
import { foldString } from './fold.ts';
import {
  ESCAPE_GADGET_MEMBERS,
  ESCAPE_GLOBAL_NAMES,
  FORBIDDEN_CONSTRUCTOR_GLOBALS,
  SENSITIVE_GLOBAL_NAMES,
  isDangerousKey,
} from './rules.ts';
import type { Confidence, Diagnostic, Severity } from './types.ts';

/* ----------------------------- abstract values ---------------------------- */

type GadgetKind =
  | 'eval'
  | 'ctor'
  | 'function-ctor'
  | 'proxy'
  | 'reflect'
  | 'symbol-unscopables'
  | 'escaped-fn';

interface AbsConst {
  kind: 'const';
  value: string | number | boolean | null | undefined;
}

interface AbsTaint {
  kind: 'taint';
  reason: string;
}

interface AbsObj {
  kind: 'obj';
  props: Map<string, Abs>;
  tainted: boolean;
  builtin?: string;
  globalName?: string;
  error?: boolean;
}

interface AbsArr {
  kind: 'arr';
  items: Abs[];
  tainted: boolean;
}

interface AbsGadget {
  kind: 'gadget';
  gadget: GadgetKind;
  via?: 'global' | 'chain' | 'alias';
}

interface AbsBuiltinMethod {
  kind: 'builtin-method';
  owner: string;
  method: string;
  receiver?: Abs;
}

interface AbsFunction {
  kind: 'function';
  node: FunctionExpressionNode | ArrowFunctionNode | FunctionDeclarationNode;
}

interface AbsUnknown {
  kind: 'unknown';
}

type Abs =
  | AbsConst
  | AbsTaint
  | AbsObj
  | AbsArr
  | AbsGadget
  | AbsBuiltinMethod
  | AbsFunction
  | AbsUnknown;

const constAbs = (value: AbsConst['value']): Abs => ({ kind: 'const', value });
const taintAbs = (reason: string): Abs => ({ kind: 'taint', reason });
const unknownAbs = (): Abs => ({ kind: 'unknown' });

type KeyResolution =
  | { status: 'literal'; key: string }
  | { status: 'tainted' }
  | { status: 'unknown' };

class Scope {
  readonly vars = new Map<string, Abs>();
  readonly parent: Scope | null;

  constructor(parent: Scope | null = null) {
    this.parent = parent;
  }

  declare(name: string, value: Abs): void {
    this.vars.set(name, value);
  }

  lookup(name: string): Abs | undefined {
    if (this.vars.has(name)) return this.vars.get(name);
    return this.parent?.lookup(name);
  }

  assign(name: string, value: Abs): void {
    if (this.vars.has(name)) {
      this.vars.set(name, value);
      return;
    }
    if (this.parent) {
      this.parent.assign(name, value);
      return;
    }
    this.vars.set(name, value);
  }
}

interface EmitOptions {
  confidence?: Confidence;
  detail?: Record<string, string | number | boolean>;
}

export class SecurityAnalyzer {
  private readonly diagnostics: Diagnostic[] = [];
  private readonly rootScope = new Scope();
  private readonly analyzedFunctions = new WeakSet<object>();
  private readonly source: string;

  constructor(source: string) {
    this.source = source;
  }

  analyze(program: ProgramNode): Diagnostic[] {
    this.syntaxWalk(program);
    this.execStatements(program.body, this.rootScope);
    // Guarantee every function body is modeled even if a context was not
    // reached by the ordered execution (e.g. callbacks hidden in unusual slots).
    this.collectAndAnalyzeFunctions(program, this.rootScope);

    const seen = new Set<string>();
    const sorted = [...this.diagnostics].sort((a, b) =>
      a.line - b.line || a.column - b.column || a.code.localeCompare(b.code));
    return sorted.filter((d) => {
      const key = `${d.code}|${d.line}|${d.column}|${d.message}`;
      if (seen.has(key)) return false;
      seen.add(key);
      return true;
    });
  }

  /* ---------------------------- diagnostics ---------------------------- */

  private emit(
    code: string,
    severity: Severity,
    node: { loc: Span },
    message: string,
    options: EmitOptions = {},
  ): void {
    const loc = node.loc;
    const excerpt = this.source
      .slice(loc.start.offset, loc.end.offset)
      .replace(/\s+/g, ' ')
      .trim()
      .slice(0, 160);
    const diagnostic: Diagnostic = {
      code,
      ruleId: code,
      severity,
      message,
      line: loc.start.line,
      column: loc.start.column,
      endLine: loc.end.line,
      endColumn: loc.end.column,
      ...(options.confidence ? { confidence: options.confidence } : {}),
      ...(excerpt ? { evidence: excerpt } : {}),
      ...(options.detail ? { detail: options.detail } : {}),
    };
    this.diagnostics.push(diagnostic);
  }

  /* ----------------------- syntactic escape scan ---------------------- */

  private syntaxWalk(node: AstNode | null | undefined): void {
    if (!node) return;
    switch (node.type) {
      case 'Program':
        node.body.forEach((statement) => this.syntaxWalk(statement));
        break;

      case 'Literal':
      case 'ThisExpression':
      case 'DebuggerStatement':
      case 'EmptyStatement':
        break;

      case 'Identifier':
        this.checkIdentifierReference(node.name, node);
        break;

      case 'TemplateLiteral':
        node.expressions.forEach((expression) => this.syntaxWalk(expression));
        break;

      case 'MemberExpression':
        this.syntaxWalk(node.object);
        if (node.computed) this.syntaxWalk(node.property);
        this.checkMemberGadgets(node);
        break;

      case 'CallExpression':
        this.syntaxWalk(node.callee);
        node.args.forEach((arg) => this.syntaxWalk(arg));
        break;

      case 'NewExpression':
        this.syntaxWalk(node.callee);
        node.args.forEach((arg) => this.syntaxWalk(arg));
        break;

      case 'ImportExpression':
        this.emit(
          'DYNAMIC_IMPORT', 'error', node,
          '禁止使用动态 import() 加载模块：沙箱内不允许任意代码/模块加载。',
          { confidence: 'high' },
        );
        this.syntaxWalk(node.source);
        break;

      case 'BinaryExpression':
        this.syntaxWalk(node.left);
        this.syntaxWalk(node.right);
        break;

      case 'LogicalExpression':
        this.syntaxWalk(node.left);
        this.syntaxWalk(node.right);
        break;

      case 'UnaryExpression':
        this.syntaxWalk(node.argument);
        break;

      case 'UpdateExpression':
        this.syntaxWalk(node.argument);
        break;

      case 'AssignmentExpression':
        this.syntaxWalk(node.left);
        this.syntaxWalk(node.right);
        break;

      case 'ConditionalExpression':
        this.syntaxWalk(node.test);
        this.syntaxWalk(node.consequent);
        this.syntaxWalk(node.alternate);
        break;

      case 'SequenceExpression':
        node.expressions.forEach((expression) => this.syntaxWalk(expression));
        break;

      case 'ArrayExpression':
        node.elements.forEach((element) => this.syntaxWalk(element));
        break;

      case 'SpreadElement':
        this.syntaxWalk(node.argument);
        break;

      case 'Property':
        if (node.computed) this.syntaxWalk(node.key);
        this.syntaxWalk(node.value);
        break;

      case 'ObjectExpression':
        node.properties.forEach((property) => this.syntaxWalk(property));
        break;

      case 'FunctionExpression':
      case 'ArrowFunction':
        node.params.forEach((param) => this.syntaxWalk(param));
        this.syntaxWalk(node.body);
        break;

      case 'FunctionDeclaration':
        node.params.forEach((param) => this.syntaxWalk(param));
        this.syntaxWalk(node.body);
        break;

      case 'IdentifierPattern':
        break;

      case 'ObjectPattern':
        node.properties.forEach((property) => this.syntaxWalk(property));
        break;

      case 'ObjectPatternProperty':
        if (node.computed) this.syntaxWalk(node.key);
        this.syntaxWalk(node.value);
        break;

      case 'ArrayPattern':
        node.elements.forEach((element) => this.syntaxWalk(element));
        break;

      case 'RestElement':
        this.syntaxWalk(node.argument);
        break;

      case 'AssignmentPattern':
        this.syntaxWalk(node.left);
        this.syntaxWalk(node.right);
        break;

      case 'BlockStatement':
        node.body.forEach((statement) => this.syntaxWalk(statement));
        break;

      case 'ExpressionStatement':
        this.syntaxWalk(node.expression);
        break;

      case 'VariableDeclaration':
        node.declarations.forEach((declaration) => this.syntaxWalk(declaration));
        break;

      case 'VariableDeclarator':
        this.syntaxWalk(node.id);
        this.syntaxWalk(node.init);
        break;

      case 'IfStatement':
        this.syntaxWalk(node.test);
        this.syntaxWalk(node.consequent);
        this.syntaxWalk(node.alternate);
        break;

      case 'WhileStatement':
        this.syntaxWalk(node.test);
        this.syntaxWalk(node.body);
        break;

      case 'DoWhileStatement':
        this.syntaxWalk(node.test);
        this.syntaxWalk(node.body);
        break;

      case 'ForStatement':
        this.syntaxWalk(node.init);
        this.syntaxWalk(node.test);
        this.syntaxWalk(node.update);
        this.syntaxWalk(node.body);
        break;

      case 'ForInStatement':
      case 'ForOfStatement':
        this.syntaxWalk(node.left);
        this.syntaxWalk(node.right);
        this.syntaxWalk(node.body);
        break;

      case 'ReturnStatement':
        this.syntaxWalk(node.argument);
        break;

      case 'ThrowStatement':
        this.syntaxWalk(node.argument);
        break;

      case 'TryStatement':
        this.syntaxWalk(node.block);
        this.syntaxWalk(node.handler);
        this.syntaxWalk(node.finalizer);
        break;

      case 'CatchClause':
        this.syntaxWalk(node.param);
        this.syntaxWalk(node.body);
        break;

      case 'SwitchStatement':
        this.syntaxWalk(node.discriminant);
        node.cases.forEach((switchCase) => this.syntaxWalk(switchCase));
        break;

      case 'SwitchCase':
        this.syntaxWalk(node.test);
        node.consequent.forEach((statement) => this.syntaxWalk(statement));
        break;

      case 'BreakStatement':
      case 'ContinueStatement':
        break;

      case 'WithStatement':
        this.emit(
          'WITH_STATEMENT', 'error', node,
          '禁止使用 with 语句：它会动态劫持作用域链，是沙箱逃逸的常见辅助手段。',
          { confidence: 'high' },
        );
        this.syntaxWalk(node.object);
        this.syntaxWalk(node.body);
        break;

      case 'LabeledStatement':
        this.syntaxWalk(node.body);
        break;

      default:
        break;
    }
  }

  private checkIdentifierReference(name: string, node: { loc: Span }): void {
    if (name === 'eval') {
      this.emit(
        'EVAL_USAGE', 'error', node,
        '禁止直接使用 eval()：它会在当前作用域执行任意动态代码，绕过沙箱审查。',
        { confidence: 'high' },
      );
      return;
    }
    if (FORBIDDEN_CONSTRUCTOR_GLOBALS.has(name)) {
      this.emit(
        'FUNCTION_CONSTRUCTOR', 'error', node,
        `禁止引用动态代码构造器 ${name}：${name} 可从字符串创建任意函数，等价于 eval。`,
        { confidence: 'high', detail: { global: name } },
      );
      return;
    }
    if (name === 'Proxy') {
      this.emit(
        'PROXY_USAGE', 'error', node,
        '禁止使用 Proxy：Proxy 可劫持对象的全部操作并干扰沙箱边界与安全检查。',
        { confidence: 'high' },
      );
      return;
    }
    if (name === 'Reflect') {
      this.emit(
        'REFLECT_USAGE', 'error', node,
        '禁止使用 Reflect：Reflect 提供底层对象拦截/元编程能力，可被用于逃逸劫持。',
        { confidence: 'high' },
      );
      return;
    }
    if (SENSITIVE_GLOBAL_NAMES.has(name)) {
      this.emit(
        'SENSITIVE_GLOBAL_ACCESS', 'error', node,
        `禁止访问宿主敏感全局对象 "${name}"：规则脚本必须运行在隔离沙箱全局环境中。`,
        { confidence: 'high', detail: { global: name } },
      );
    }
  }

  /** Pure (scope-free) key resolution for syntactic gadget checks. */
  private syntacticKey(node: ExpressionNode): string | null {
    if (node.type === 'Identifier') return node.name;
    return foldString(node) ?? null;
  }

  private checkMemberGadgets(node: MemberExpressionNode): void {
    const key = this.syntacticKey(node.property);
    if (key === null) return;

    if (key === 'eval') {
      this.emit(
        'EVAL_USAGE', 'error', node,
        '禁止通过成员访问间接引用 eval（例如 obj.eval(...)、globalThis["eval"]）。',
        { confidence: 'high' },
      );
      return;
    }

    if (key === 'unscopables' && node.object.type === 'Identifier' &&
        node.object.name === 'Symbol') {
      this.emit(
        'ESCAPE_GADGET', 'error', node,
        '禁止访问 Symbol.unscopables：该符号可控制 with 作用域遮蔽，是经典沙箱逃逸 gadget。',
        { confidence: 'high', detail: { gadget: 'Symbol.unscopables' } },
      );
      return;
    }

    if ((key === 'callee' || key === 'caller') &&
        node.object.type === 'Identifier' && node.object.name === 'arguments') {
      this.emit(
        'ESCAPE_GADGET', 'error', node,
        `禁止访问 arguments.${key}：可借函数调用栈回溯获取宿主函数与构造器。`,
        { confidence: 'high', detail: { gadget: `arguments.${key}` } },
      );
      return;
    }

    // X.constructor.constructor — reaches the Function constructor.
    if (key === 'constructor' && node.object.type === 'MemberExpression') {
      const innerKey = this.syntacticKey(node.object.property);
      if (innerKey === 'constructor') {
        this.emit(
          'CONSTRUCTOR_ESCAPE', 'error', node,
          '检测到 *.constructor.constructor 链：可经由对象构造器的构造器拿到 Function，' +
            '配合 ("return this") 即可逃逸到宿主全局对象。',
          { confidence: 'high', detail: { chain: '*.constructor.constructor' } },
        );
      }
    }

    // Symbol["unscopables"] computed form.
    if (key === 'unscopables' && node.object.type === 'Identifier' &&
        node.object.name !== 'Symbol') {
      // Computed fold already resolved the key; flag any unscopables access.
      this.emit(
        'ESCAPE_GADGET', 'error', node,
        '禁止访问 Symbol.unscopables 逃逸 gadget（动态键形式）。',
        { confidence: 'medium', detail: { gadget: 'Symbol.unscopables' } },
      );
    }

    if (ESCAPE_GADGET_MEMBERS.has(key) && key !== 'unscopables' &&
        !(key === 'callee' || key === 'caller')) {
      this.emit(
        'ESCAPE_GADGET', 'warning', node,
        `关注可疑逃逸成员访问 ".${key}"。`,
      );
    }
  }

  /* ----------------------------- dataflow ------------------------------ */

  private execStatements(statements: StatementNode[], scope: Scope): void {
    for (const statement of statements) this.execStatement(statement, scope);
  }

  private execStatement(statement: StatementNode, scope: Scope): void {
    switch (statement.type) {
      case 'BlockStatement':
        this.execStatements(statement.body, scope);
        break;
      case 'ExpressionStatement':
        this.evalExpression(statement.expression, scope);
        break;
      case 'EmptyStatement':
      case 'DebuggerStatement':
      case 'BreakStatement':
      case 'ContinueStatement':
        break;
      case 'VariableDeclaration':
        this.execVariableDeclaration(statement, scope);
        break;
      case 'FunctionDeclaration':
        scope.declare(statement.id.name, { kind: 'function', node: statement });
        this.analyzeFunction(statement.params, statement.body, scope, statement);
        break;
      case 'IfStatement':
        this.evalExpression(statement.test, scope);
        this.execStatement(statement.consequent, scope);
        if (statement.alternate) this.execStatement(statement.alternate, scope);
        break;
      case 'WhileStatement':
        this.evalExpression(statement.test, scope);
        this.execStatement(statement.body, scope);
        break;
      case 'DoWhileStatement':
        this.execStatement(statement.body, scope);
        this.evalExpression(statement.test, scope);
        break;
      case 'ForStatement':
        if (statement.init) {
          if (statement.init.type === 'VariableDeclaration') {
            this.execVariableDeclaration(statement.init, scope);
          } else {
            this.evalExpression(statement.init, scope);
          }
        }
        if (statement.test) this.evalExpression(statement.test, scope);
        if (statement.update) this.evalExpression(statement.update, scope);
        this.execStatement(statement.body, scope);
        break;
      case 'ForInStatement': {
        this.evalExpression(statement.right, scope);
        const keyAbs = taintAbs('for...in 枚举键（来自不可信/动态对象）');
        this.bindLoopLeft(statement.left, keyAbs, scope);
        this.execStatement(statement.body, scope);
        break;
      }
      case 'ForOfStatement': {
        const rightAbs = this.evalExpression(statement.right, scope);
        const elementAbs = this.forOfElementAbs(statement.right, rightAbs);
        this.bindLoopLeft(statement.left, elementAbs, scope);
        this.execStatement(statement.body, scope);
        break;
      }
      case 'ReturnStatement':
        if (statement.argument) this.evalExpression(statement.argument, scope);
        break;
      case 'ThrowStatement':
        this.evalExpression(statement.argument, scope);
        break;
      case 'TryStatement':
        this.execStatement(statement.block, scope);
        if (statement.handler) {
          const catchScope = new Scope(scope);
          if (statement.handler.param) {
            this.bindPattern(
              statement.handler.param,
              { kind: 'obj', props: new Map(), tainted: true, error: true },
              catchScope,
            );
          }
          this.execStatement(statement.handler.body, catchScope);
        }
        if (statement.finalizer) this.execStatement(statement.finalizer, scope);
        break;
      case 'SwitchStatement':
        this.evalExpression(statement.discriminant, scope);
        for (const switchCase of statement.cases) {
          if (switchCase.test) this.evalExpression(switchCase.test, scope);
          this.execStatements(switchCase.consequent, scope);
        }
        break;
      case 'WithStatement':
        this.evalExpression(statement.object, scope);
        this.execStatement(statement.body, scope);
        break;
      case 'LabeledStatement':
        this.execStatement(statement.body, scope);
        break;
      default:
        break;
    }
  }

  private execVariableDeclaration(
    declaration: VariableDeclarationNode,
    scope: Scope,
  ): void {
    for (const declarator of declaration.declarations) {
      const initAbs = declarator.init
        ? this.evalExpression(declarator.init, scope)
        : unknownAbs();
      this.bindPattern(declarator.id, initAbs, scope);
    }
  }

  private bindLoopLeft(
    left: import('./ast.ts').ForInStatementNode['left'],
    abs: Abs,
    scope: Scope,
  ): void {
    if (left.type === 'VariableDeclaration') {
      this.execVariableDeclaration(left, scope);
      // The initializer is absent for `for (const k in ...)`; bind patterns
      // to the loop key abstraction instead.
      for (const declarator of left.declarations) {
        this.bindPattern(declarator.id, abs, scope);
      }
    } else if (left.type === 'Identifier') {
      scope.assign(left.name, abs);
    } else {
      this.bindPattern(left as PatternNode, abs, scope);
    }
  }

  private forOfElementAbs(rightNode: ExpressionNode, rightAbs: Abs): Abs {
    if (rightNode.type === 'CallExpression' &&
        rightNode.callee.type === 'MemberExpression' &&
        !rightNode.callee.computed &&
        rightNode.callee.property.type === 'Identifier' &&
        (rightNode.callee.property.name === 'keys' ||
          rightNode.callee.property.name === 'entries')) {
      return taintAbs('Object.keys/entries 枚举键');
    }
    if (rightAbs.kind === 'taint') return taintAbs('for...of 迭代自不可信数据');
    if (rightAbs.kind === 'obj' && rightAbs.tainted) {
      return taintAbs('for...of 迭代自不可信对象');
    }
    if (rightAbs.kind === 'arr') {
      if (rightAbs.tainted) return taintAbs('for...of 迭代自不可信数组');
      const merged = rightAbs.items.find((item) => item.kind === 'taint');
      return merged ?? unknownAbs();
    }
    return unknownAbs();
  }

  /* ---------------------------- pattern bind --------------------------- */

  private bindPattern(pattern: PatternNode, source: Abs, scope: Scope): void {
    switch (pattern.type) {
      case 'IdentifierPattern':
        scope.declare(pattern.name, source);
        break;
      case 'AssignmentPattern':
        this.bindPattern(pattern.left, source, scope);
        break;
      case 'RestElement':
        this.bindPattern(pattern.argument, source, scope);
        break;
      case 'ObjectPattern': {
        for (const property of pattern.properties) {
          if (property.type === 'RestElement') {
            this.bindPattern(property.argument, source, scope);
            continue;
          }
          const key = this.patternKeyString(property.key, property.computed);
          if (key !== null && isDangerousKey(key)) {
            this.emit(
              'PROTOTYPE_POLLUTION', 'error', property,
              `解构模式包含危险属性键 "${key}"：从不可信数据解构 __proto__/constructor/prototype ` +
                '是原型链污染的典型入口，已拒绝该脚本。',
              { confidence: 'high', detail: { key, sink: 'destructuring-pattern' } },
            );
          }
          const child = this.propertySource(source, key);
          this.bindPattern(property.value, child, scope);
        }
        break;
      }
      case 'ArrayPattern': {
        pattern.elements.forEach((element, index) => {
          if (element === null) return;
          if (element.type === 'RestElement') {
            this.bindPattern(element.argument, source, scope);
            return;
          }
          const child = source.kind === 'arr'
            ? (source.items[index] ?? unknownAbs())
            : source.kind === 'taint'
              ? taintAbs('数组解构元素来自不可信数据')
              : unknownAbs();
          this.bindPattern(element, child, scope);
        });
        break;
      }
    }
  }

  private patternKeyString(keyNode: ExpressionNode, computed: boolean): string | null {
    if (!computed && keyNode.type === 'Identifier') return keyNode.name;
    return foldString(keyNode) ?? null;
  }

  private propertySource(source: Abs, key: string | null): Abs {
    if (source.kind === 'taint') return taintAbs(`不可信对象的属性 ${key ?? '<动态>'}`);
    if (source.kind === 'obj') {
      if (key !== null && source.props.has(key)) return source.props.get(key) as Abs;
      if (source.tainted) return taintAbs(`不可信对象的属性 ${key ?? '<动态>'}`);
    }
    if (source.kind === 'arr' && key === 'length') return constAbs(source.items.length);
    return unknownAbs();
  }

  /* --------------------------- abstract eval -------------------------- */

  private evalExpression(node: ExpressionNode, scope: Scope): Abs {
    switch (node.type) {
      case 'Literal':
        if (node.literalKind === 'string' || node.literalKind === 'number' ||
            node.literalKind === 'boolean' || node.literalKind === 'null') {
          return constAbs(node.value as string | number | boolean | null);
        }
        return unknownAbs();
      case 'Identifier':
        return this.evalIdentifier(node.name, node, scope);
      case 'ThisExpression':
        return { kind: 'obj', props: new Map(), tainted: false };
      case 'TemplateLiteral':
        return this.evalTemplate(node, scope);
      case 'MemberExpression':
        return this.evalMember(node, scope);
      case 'CallExpression':
        return this.evalCall(node, scope);
      case 'NewExpression':
        return this.evalNew(node, scope);
      case 'ImportExpression':
        return unknownAbs();
      case 'BinaryExpression':
        return this.evalBinary(node, scope);
      case 'LogicalExpression': {
        const left = this.evalExpression(node.left, scope);
        const right = this.evalExpression(node.right, scope);
        return this.mergeAbs(left, right);
      }
      case 'UnaryExpression':
        return this.evalUnary(node, scope);
      case 'UpdateExpression':
        this.evalExpression(node.argument, scope);
        return unknownAbs();
      case 'AssignmentExpression':
        return this.evalAssignment(node, scope);
      case 'ConditionalExpression': {
        this.evalExpression(node.test, scope);
        const consequent = this.evalExpression(node.consequent, scope);
        const alternate = this.evalExpression(node.alternate, scope);
        return this.mergeAbs(consequent, alternate);
      }
      case 'SequenceExpression': {
        let last: Abs = unknownAbs();
        for (const expression of node.expressions) last = this.evalExpression(expression, scope);
        return last;
      }
      case 'ArrayExpression': {
        const items = node.elements.map((element) =>
          element === null ? unknownAbs() : this.evalExpression(element, scope));
        return { kind: 'arr', items, tainted: items.some((item) => item.kind === 'taint') };
      }
      case 'ObjectExpression':
        return this.evalObject(node, scope);
      case 'SpreadElement':
        return this.evalExpression(node.argument, scope);
      case 'Property':
        return this.evalExpression(node.value, scope);
      case 'FunctionExpression':
        return this.analyzeFunction(node.params, node.body, scope, node);
      case 'ArrowFunction':
        return this.analyzeFunction(node.params, node.body, scope, node);
      default:
        return unknownAbs();
    }
  }

  private evalIdentifier(name: string, node: ExpressionNode, scope: Scope): Abs {
    const binding = scope.lookup(name);
    if (binding) return binding;
    return this.globalAbs(name, node);
  }

  private globalAbs(name: string, _node: ExpressionNode): Abs {
    switch (name) {
      case 'eval':
        return { kind: 'gadget', gadget: 'eval', via: 'global' };
      case 'Function':
      case 'AsyncFunction':
      case 'GeneratorFunction':
        return { kind: 'gadget', gadget: 'function-ctor', via: 'global' };
      case 'Proxy':
        return { kind: 'gadget', gadget: 'proxy', via: 'global' };
      case 'Reflect':
        return { kind: 'gadget', gadget: 'reflect', via: 'global' };
      case 'globalThis':
      case 'window':
      case 'global':
      case 'self':
      case 'process':
      case 'require':
      case 'module':
      case 'exports':
      case 'Buffer':
      case 'Deno':
      case 'Bun':
      case 'document':
      case 'location':
      case 'navigator':
      case 'top':
      case 'parent':
      case 'frames':
        return { kind: 'obj', props: new Map(), tainted: false, globalName: name };
      case 'Object':
        return {
          kind: 'obj', builtin: 'Object', tainted: false,
          props: new Map([
            ['assign', { kind: 'builtin-method', owner: 'Object', method: 'assign' }],
            ['keys', { kind: 'builtin-method', owner: 'Object', method: 'keys' }],
            ['values', { kind: 'builtin-method', owner: 'Object', method: 'values' }],
            ['entries', { kind: 'builtin-method', owner: 'Object', method: 'entries' }],
            ['freeze', { kind: 'builtin-method', owner: 'Object', method: 'freeze' }],
            ['create', { kind: 'builtin-method', owner: 'Object', method: 'create' }],
            ['defineProperty', { kind: 'builtin-method', owner: 'Object', method: 'defineProperty' }],
            ['getOwnPropertyNames', { kind: 'builtin-method', owner: 'Object', method: 'getOwnPropertyNames' }],
          ]),
        };
      case 'JSON':
        return {
          kind: 'obj', builtin: 'JSON', tainted: false,
          props: new Map([
            ['parse', { kind: 'builtin-method', owner: 'JSON', method: 'parse' }],
            ['stringify', { kind: 'builtin-method', owner: 'JSON', method: 'stringify' }],
          ]),
        };
      case 'Symbol':
        return {
          kind: 'obj', builtin: 'Symbol', tainted: false,
          props: new Map([
            ['unscopables', { kind: 'gadget', gadget: 'symbol-unscopables', via: 'global' }],
            ['iterator', { kind: 'const', value: 'Symbol.iterator' }],
          ]),
        };
      case 'Array':
        return {
          kind: 'obj', builtin: 'Array', tainted: false,
          props: new Map([
            ['from', { kind: 'builtin-method', owner: 'Array', method: 'from' }],
            ['of', { kind: 'builtin-method', owner: 'Array', method: 'of' }],
            ['isArray', { kind: 'builtin-method', owner: 'Array', method: 'isArray' }],
          ]),
        };
      case 'Error':
      case 'TypeError':
      case 'RangeError':
        return { kind: 'obj', builtin: name, tainted: false, props: new Map() };
      case 'console':
        return {
          kind: 'obj', builtin: 'console', tainted: false,
          props: new Map([
            ['log', { kind: 'builtin-method', owner: 'console', method: 'log' }],
            ['info', { kind: 'builtin-method', owner: 'console', method: 'info' }],
            ['warn', { kind: 'builtin-method', owner: 'console', method: 'warn' }],
            ['error', { kind: 'builtin-method', owner: 'console', method: 'error' }],
            ['debug', { kind: 'builtin-method', owner: 'console', method: 'debug' }],
          ]),
        };
      case 'undefined':
        return constAbs(undefined);
      default:
        return unknownAbs();
    }
  }

  private evalTemplate(node: import('./ast.ts').TemplateLiteralNode, scope: Scope): Abs {
    let result = '';
    let dynamic = false;
    for (let i = 0; i < node.quasis.length; i += 1) {
      result += node.quasis[i];
      if (i < node.expressions.length) {
        const value = this.evalExpression(node.expressions[i], scope);
        if (value.kind === 'const' && typeof value.value === 'string') {
          result += value.value;
        } else if (value.kind === 'const' && typeof value.value === 'number') {
          result += String(value.value);
        } else if (value.kind === 'taint') {
          dynamic = true;
        } else {
          dynamic = true;
        }
      }
    }
    if (dynamic) return taintAbs('模板字符串插值包含不可信/动态值');
    return constAbs(result);
  }

  private evalMember(node: MemberExpressionNode, scope: Scope): Abs {
    const key = this.syntacticKey(node.property);
    const objectAbs = this.evalExpression(node.object, scope);

    if (key === 'eval') return { kind: 'gadget', gadget: 'eval', via: 'alias' };

    if (key === 'constructor') {
      if (objectAbs.kind === 'gadget' && objectAbs.gadget === 'function-ctor') {
        return objectAbs;
      }
      if (objectAbs.kind === 'gadget' && objectAbs.gadget === 'ctor') {
        return { kind: 'gadget', gadget: 'function-ctor', via: 'chain' };
      }
      if (objectAbs.kind === 'function') {
        return { kind: 'gadget', gadget: 'function-ctor', via: 'chain' };
      }
      if (objectAbs.kind === 'obj' && (objectAbs.builtin === 'Object' || objectAbs.error)) {
        return { kind: 'gadget', gadget: 'function-ctor', via: 'chain' };
      }
      if (objectAbs.kind === 'obj' || objectAbs.kind === 'arr') {
        return { kind: 'gadget', gadget: 'ctor', via: 'chain' };
      }
      return { kind: 'gadget', gadget: 'ctor', via: 'chain' };
    }

    if (key === 'prototype') {
      if (objectAbs.kind === 'gadget' || objectAbs.kind === 'function') {
        return { kind: 'obj', props: new Map(), tainted: false, builtin: 'prototype' };
      }
      return unknownAbs();
    }

    if (objectAbs.kind === 'obj') {
      if (key !== null && objectAbs.props.has(key)) {
        return objectAbs.props.get(key) as Abs;
      }
      if (objectAbs.tainted) return taintAbs(`不可信对象的属性 ${key ?? '<动态键>'}`);
      return unknownAbs();
    }

    if (objectAbs.kind === 'arr') {
      if (key === 'join' || key === 'push' || key === 'pop' || key === 'map' ||
          key === 'filter' || key === 'forEach' || key === 'slice' || key === 'concat' ||
          key === 'reduce' || key === 'find' || key === 'includes' || key === 'indexOf') {
        return { kind: 'builtin-method', owner: 'Array', method: key, receiver: objectAbs };
      }
      if (key !== null && /^\d+$/.test(key)) {
        return objectAbs.items[Number(key)] ?? unknownAbs();
      }
      if (objectAbs.tainted) return taintAbs('不可信数组的属性访问');
      return unknownAbs();
    }

    if (objectAbs.kind === 'taint') {
      return taintAbs(`不可信数据的成员访问 ${key ?? '<动态键>'}`);
    }

    if (objectAbs.kind === 'gadget' && objectAbs.gadget === 'symbol-unscopables') {
      return objectAbs;
    }

    if (node.computed) {
      const keyAbs = this.evalExpression(node.property, scope);
      if (keyAbs.kind === 'taint') return taintAbs('动态计算属性访问');
    }
    return unknownAbs();
  }

  private evalUnary(node: import('./ast.ts').UnaryExpressionNode, scope: Scope): Abs {
    const argument = this.evalExpression(node.argument, scope);
    if (node.operator === 'typeof') {
      if (argument.kind === 'const') return constAbs(typeof argument.value);
      if (argument.kind === 'gadget') return constAbs('function');
      if (argument.kind === 'taint') return constAbs('string');
      return constAbs('unknown');
    }
    if (node.operator === '-' && argument.kind === 'const' && typeof argument.value === 'number') {
      return constAbs(-argument.value);
    }
    if (node.operator === '!' && argument.kind === 'const') {
      return constAbs(!argument.value);
    }
    if (node.operator === 'await') return argument;
    return unknownAbs();
  }

  private mergeAbs(left: Abs, right: Abs): Abs {
    if (left.kind === 'taint' || right.kind === 'taint') {
      return taintAbs('合并路径中包含不可信数据');
    }
    if (left.kind === 'const' && right.kind === 'const' && left.value === right.value) {
      return left;
    }
    if (left.kind === 'obj' && right.kind === 'obj') {
      return {
        kind: 'obj',
        props: new Map([...left.props, ...right.props]),
        tainted: left.tainted || right.tainted,
      };
    }
    return unknownAbs();
  }

  private evalBinary(node: import('./ast.ts').BinaryExpressionNode, scope: Scope): Abs {
    const left = this.evalExpression(node.left, scope);
    const right = this.evalExpression(node.right, scope);
    if (node.operator === '+') {
      if (left.kind === 'const' && right.kind === 'const') {
        return constAbs(this.loosePlus(left.value, right.value));
      }
      if (left.kind === 'taint' || right.kind === 'taint') {
        return taintAbs('字符串拼接/加法引入不可信值');
      }
      return unknownAbs();
    }
    if (left.kind === 'const' && right.kind === 'const' &&
        typeof left.value === 'number' && typeof right.value === 'number') {
      switch (node.operator) {
        case '-': return constAbs(left.value - right.value);
        case '*': return constAbs(left.value * right.value);
        case '/': return constAbs(left.value / right.value);
        case '%': return constAbs(left.value % right.value);
        case '**': return constAbs(left.value ** right.value);
        case '==': case '===': return constAbs(left.value === right.value);
        case '!=': case '!==': return constAbs(left.value !== right.value);
        case '<': return constAbs(left.value < right.value);
        case '>': return constAbs(left.value > right.value);
        case '<=': return constAbs(left.value <= right.value);
        case '>=': return constAbs(left.value >= right.value);
        default: return unknownAbs();
      }
    }
    if ((node.operator === '==' || node.operator === '===' ||
         node.operator === '!=' || node.operator === '!==') &&
        (left.kind === 'taint' || right.kind === 'taint')) {
      return constAbs(false);
    }
    return unknownAbs();
  }

  private loosePlus(left: AbsConst['value'], right: AbsConst['value']): string | number {
    if (typeof left === 'string' || typeof right === 'string') {
      return String(left ?? '') + String(right ?? '');
    }
    return (Number(left) || 0) + (Number(right) || 0);
  }

  /* ----------------------------- assignment ---------------------------- */

  private evalAssignment(node: AssignmentExpressionNode, scope: Scope): Abs {
    if (node.left.type === 'Identifier') {
      const rightAbs = this.evalExpression(node.right, scope);
      if (node.operator === '=') {
        scope.assign(node.left.name, rightAbs);
      } else {
        const old = scope.lookup(node.left.name) ?? unknownAbs();
        const combined = this.compoundCombine(node.operator, old, rightAbs);
        scope.assign(node.left.name, combined);
        return combined;
      }
      return rightAbs;
    }

    if (node.left.type === 'MemberExpression') {
      const rightAbs = this.evalExpression(node.right, scope);
      this.checkMemberWrite(node.left, scope);
      this.updateMemberAbstract(node.left, node.operator, rightAbs, scope);
      return rightAbs;
    }

    if (node.left.type === 'ObjectExpression' || node.left.type === 'ArrayExpression') {
      const sourceAbs = this.evalExpression(node.right, scope);
      this.applyDestructureAssignment(node.left, sourceAbs, node, scope);
      return sourceAbs;
    }

    return this.evalExpression(node.right, scope);
  }

  private compoundCombine(operator: string, old: Abs, right: Abs): Abs {
    if (operator === '+=' && old.kind === 'const' && right.kind === 'const') {
      return constAbs(this.loosePlus(old.value, right.value));
    }
    if ((old.kind === 'taint') || (right.kind === 'taint')) {
      return taintAbs('复合赋值传播不可信值');
    }
    return right;
  }

  private updateMemberAbstract(
    member: MemberExpressionNode,
    operator: string,
    rightAbs: Abs,
    scope: Scope,
  ): void {
    const baseAbs = this.evalExpression(member.object, scope);
    const key = this.resolveKey(member, scope);
    if (baseAbs.kind !== 'obj') return;
    if (key.status !== 'literal') return;
    let value = rightAbs;
    if (operator !== '=') {
      const previous = baseAbs.props.get(key.key) ?? unknownAbs();
      value = this.compoundCombine(operator, previous, rightAbs);
    }
    baseAbs.props.set(key.key, value);
  }

  /**
   * Flatten an assignment target chain and report dangerous/tainted key hops.
   */
  private checkMemberWrite(
    target: MemberExpressionNode,
    scope: Scope,
  ): void {
    const hops: { member: MemberExpressionNode; key: KeyResolution }[] = [];
    let cursor: ExpressionNode = target;
    while (cursor.type === 'MemberExpression') {
      hops.unshift({ member: cursor, key: this.resolveKey(cursor, scope) });
      cursor = cursor.object;
    }

    const chainDescription = hops
      .map((hop) => {
        if (hop.key.status === 'literal') return JSON.stringify(hop.key.key);
        if (hop.key.status === 'tainted') return '<tainted-key>';
        return '<dynamic-key>';
      })
      .join(' → ');

    for (const hop of hops) {
      if (hop.key.status === 'literal' && isDangerousKey(hop.key.key)) {
        const key = hop.key.key;
        const message = key === '__proto__'
          ? `检测到原型链污染写入：赋值目标链 ${chainDescription} 中还原出危险键 "__proto__"。` +
            '该键由字符串拼接/模板字面量/Unicode 转义/数组 join 或别名传播还原，' +
            '写入会触发 Object.prototype 污染。'
          : `检测到原型链/构造器越权写入：赋值目标链 ${chainDescription} 中包含危险键 "${key}"，` +
            '沿 constructor/prototype 链写入可能篡改全局原型或获取宿主构造器。';
        this.emit('PROTOTYPE_POLLUTION', 'error', hop.member.property, message, {
          confidence: 'high',
          detail: { key, chain: chainDescription, sink: 'computed-write' },
        });
      } else if (hop.key.status === 'tainted') {
        this.emit(
          'PROTOTYPE_POLLUTION', 'error', hop.member.property,
          `不可信输入派生的动态键流入计算属性写入（目标链 [${chainDescription}]）。` +
            '攻击者可将键构造为 "__proto__"/"constructor"/"prototype"，' +
            '结合嵌套写入或深度合并造成原型链污染（越权）。',
          { confidence: 'medium', detail: { chain: chainDescription, sink: 'tainted-computed-write' } },
        );
      } else if (hop.key.status === 'unknown' && hop.member.computed) {
        this.emit(
          'DYNAMIC_KEY_WRITE', 'warning', hop.member.property,
          `计算属性写入的键无法静态确定（目标链 [${chainDescription}]），建议对键做白名单校验后再写入。`,
          { confidence: 'low', detail: { chain: chainDescription } },
        );
      }
    }
  }

  private resolveKey(member: MemberExpressionNode, scope: Scope): KeyResolution {
    const node = member.property;
    if (!member.computed && node.type === 'Identifier') {
      return { status: 'literal', key: node.name };
    }
    const folded = foldString(node);
    if (folded !== undefined) return { status: 'literal', key: folded };
    const abs = this.evalExpression(node, scope);
    if (abs.kind === 'const' && typeof abs.value === 'string') {
      return { status: 'literal', key: abs.value };
    }
    if (abs.kind === 'const' && typeof abs.value === 'number') {
      return { status: 'literal', key: String(abs.value) };
    }
    if (abs.kind === 'taint') return { status: 'tainted' };
    return { status: 'unknown' };
  }

  /* --------------------- destructuring assignment targets -------------- */

  private applyDestructureAssignment(
    target: ObjectExpressionNode | ArrayExpressionNode,
    sourceAbs: Abs,
    assignment: AssignmentExpressionNode,
    scope: Scope,
  ): void {
    if (target.type === 'ObjectExpression') {
      for (const property of target.properties) {
        if (property.type === 'SpreadElement') {
          if (property.argument.type === 'Identifier') {
            scope.assign(property.argument.name, sourceAbs);
          } else {
            this.evalExpression(property.argument, scope);
          }
          continue;
        }
        const key = this.patternKeyString(property.key, property.computed);
        if (key !== null && isDangerousKey(key)) {
          this.emit(
            'PROTOTYPE_POLLUTION', 'error', property,
            `解构赋值目标/模式包含危险键 "${key}"，存在原型链污染风险。`,
            { confidence: 'high', detail: { key, sink: 'destructuring-assignment' } },
          );
        }
        const child = this.propertySource(sourceAbs, key);
        this.assignDestructureTarget(property.value, child, assignment, scope);
      }
      return;
    }

    target.elements.forEach((element) => {
      if (element === null) return;
      if (element.type === 'SpreadElement') {
        if (element.argument.type === 'Identifier') scope.assign(element.argument.name, sourceAbs);
        else this.evalExpression(element.argument, scope);
        return;
      }
      const child = sourceAbs.kind === 'arr'
        ? (sourceAbs.items[target.elements.indexOf(element)] ?? unknownAbs())
        : sourceAbs.kind === 'taint'
          ? taintAbs('数组解构赋值元素来自不可信数据')
          : unknownAbs();
      this.assignDestructureTarget(element, child, assignment, scope);
    });
  }

  /** Assign a value into one destructuring target (identifier/member/nested). */
  private assignDestructureTarget(
    target: ExpressionNode,
    valueAbs: Abs,
    assignment: AssignmentExpressionNode,
    scope: Scope,
  ): void {
    if (target.type === 'Identifier') {
      scope.assign(target.name, valueAbs);
    } else if (target.type === 'MemberExpression') {
      this.checkMemberWrite(target, scope);
      this.updateMemberAbstract(target, '=', valueAbs, scope);
    } else if (target.type === 'ObjectExpression' || target.type === 'ArrayExpression') {
      this.applyDestructureAssignment(target, valueAbs, assignment, scope);
    } else {
      this.evalExpression(target, scope);
    }
  }

  /* ------------------------------ objects ------------------------------ */

  private evalObject(node: import('./ast.ts').ObjectExpressionNode, scope: Scope): AbsObj {
    const props = new Map<string, Abs>();
    let tainted = false;
    for (const property of node.properties) {
      if (property.type === 'SpreadElement') {
        const spreadAbs = this.evalExpression(property.argument, scope);
        if (spreadAbs.kind === 'taint') {
          tainted = true;
          this.emit(
            'PROTOTYPE_POLLUTION', 'error', property,
            '对象展开合并不可信数据（{ ...untrusted }）：展开源可能携带 "__proto__" 等危险键，' +
              '合并后可污染原型链或越权覆盖。',
            { confidence: 'medium', detail: { sink: 'object-spread' } },
          );
        } else if (spreadAbs.kind === 'obj') {
          if (spreadAbs.tainted) tainted = true;
          for (const [key, value] of spreadAbs.props) props.set(key, value);
          if (spreadAbs.props.has('__proto__') || spreadAbs.props.has('constructor')) {
            this.emit(
              'PROTOTYPE_POLLUTION', 'error', property,
              '对象展开的源对象包含危险键（__proto__/constructor），展开合并存在原型污染风险。',
              { confidence: 'high', detail: { sink: 'object-spread-dangerous-key' } },
            );
          }
        }
        continue;
      }

      const key = this.patternKeyString(property.key, property.computed);
      const valueAbs = this.evalExpression(property.value, scope);
      if (key === '__proto__' && !property.computed) {
        this.emit(
          'PROTOTYPE_POLLUTION', 'error', property,
          '对象字面量直接使用 __proto__ 键：该语法会设置对象原型，若值来自不可信输入即构成原型污染。',
          { confidence: 'high', detail: { key: '__proto__', sink: 'object-literal-proto' } },
        );
        tainted = true;
      }
      if (key !== null) props.set(key, valueAbs);
    }
    return { kind: 'obj', props, tainted };
  }

  /* ------------------------------- calls ------------------------------- */

  private evalCall(node: import('./ast.ts').CallExpressionNode, scope: Scope): Abs {
    const calleeAbs = this.evalExpression(node.callee, scope);
    const argAbs = node.args.map((arg) =>
      arg.type === 'SpreadElement' ? this.evalExpression(arg.argument, scope) : this.evalExpression(arg, scope));

    // Alias-mediated escape primitives (`const e = eval; e(...)`).
    if (node.callee.type === 'Identifier') {
      const binding = scope.lookup(node.callee.name);
      if (binding && binding.kind === 'gadget') {
        this.reportGadgetCall(binding, node);
        if (binding.gadget === 'function-ctor') {
          return { kind: 'gadget', gadget: 'escaped-fn', via: 'alias' };
        }
        if (binding.gadget === 'escaped-fn') return unknownAbs();
      }
    }

    if (calleeAbs.kind === 'builtin-method') {
      return this.evalBuiltinCall(calleeAbs, node, argAbs, scope);
    }

    // Conservative taint propagation: a call whose receiver or arguments
    // derive from untrusted data returns an untrusted value (covers
    // transformations such as `k.toLowerCase()` or `formatKey(k)`).
    const callTainted = calleeAbs.kind === 'taint' ||
      argAbs.some((argument) => argument.kind === 'taint');
    return callTainted ? taintAbs('调用结果派生自不可信输入') : unknownAbs();
  }

  private reportGadgetCall(gadget: AbsGadget, node: { loc: Span }): void {
    switch (gadget.gadget) {
      case 'eval':
        this.emit('EVAL_USAGE', 'error', node, '通过别名调用 eval 执行动态代码，已拦截。', { confidence: 'high' });
        break;
      case 'function-ctor':
        if (gadget.via === 'chain') {
          this.emit(
            'CONSTRUCTOR_ESCAPE', 'error', node,
            '通过 constructor.constructor 别名调用 Function 构造器执行字符串代码，构成沙箱逃逸。',
            { confidence: 'high' },
          );
        } else {
          this.emit('FUNCTION_CONSTRUCTOR', 'error', node, '通过别名调用 Function/AsyncFunction/GeneratorFunction 构造器。', { confidence: 'high' });
        }
        break;
      case 'proxy':
        this.emit('PROXY_USAGE', 'error', node, '通过别名使用 Proxy 劫持。', { confidence: 'high' });
        break;
      case 'reflect':
        this.emit('REFLECT_USAGE', 'error', node, '通过别名使用 Reflect。', { confidence: 'high' });
        break;
      case 'escaped-fn':
        this.emit(
          'CONSTRUCTOR_ESCAPE', 'error', node,
          '调用由 constructor.constructor("return this") 逃逸得到的宿主函数，已拦截。',
          { confidence: 'high' },
        );
        break;
      case 'symbol-unscopables':
        this.emit('ESCAPE_GADGET', 'error', node, '调用 Symbol.unscopables  gadget。', { confidence: 'medium' });
        break;
      case 'ctor':
        break;
    }
  }

  private evalBuiltinCall(
    callee: AbsBuiltinMethod,
    node: import('./ast.ts').CallExpressionNode,
    args: Abs[],
    _scope: Scope,
  ): Abs {
    if (callee.owner === 'Object' && callee.method === 'assign') {
      const target = args[0] ?? unknownAbs();
      for (let i = 1; i < args.length; i += 1) {
        const source = args[i];
        if (source.kind === 'taint') {
          this.emit(
            'PROTOTYPE_POLLUTION', 'error', node,
            'Object.assign(target, 不可信源)：合并不可信对象时，源中的 "__proto__" 键会触发原型 setter，' +
              '导致原型链污染。',
            { confidence: 'medium', detail: { sink: 'Object.assign' } },
          );
        } else if (source.kind === 'obj') {
          if (source.tainted) {
            this.emit(
              'PROTOTYPE_POLLUTION', 'error', node,
              'Object.assign 合并被标记为不可信的源对象，存在原型链污染风险。',
              { confidence: 'medium', detail: { sink: 'Object.assign' } },
            );
          }
          const dangerous = ['__proto__', 'constructor', 'prototype']
            .filter((key) => source.props.has(key));
          if (dangerous.length > 0) {
            this.emit(
              'PROTOTYPE_POLLUTION', 'error', node,
              `Object.assign 的源对象包含危险键 ${dangerous.join('、')}，合并写入可污染原型链。`,
              { confidence: 'high', detail: { sink: 'Object.assign', keys: dangerous.join(',') } },
            );
          }
          if (target.kind === 'obj') {
            for (const [key, value] of source.props) target.props.set(key, value);
            target.tainted = target.tainted || source.tainted;
          }
        }
      }
      return target;
    }

    if (callee.owner === 'JSON' && callee.method === 'parse') {
      const input = args[0];
      if (input && input.kind === 'const' && typeof input.value === 'string') {
        try {
          return this.absFromJson(JSON.parse(input.value) as unknown);
        } catch {
          return unknownAbs();
        }
      }
      return { kind: 'obj', props: new Map(), tainted: true };
    }

    if (callee.owner === 'Array' && callee.method === 'join' && callee.receiver?.kind === 'arr') {
      const separator = args[0];
      const sep = separator?.kind === 'const' && typeof separator.value === 'string'
        ? separator.value
        : ',';
      const parts = callee.receiver.items.map((item) => {
        if (item.kind === 'const') return String(item.value ?? '');
        if (item.kind === 'taint') return '<taint>';
        return '';
      });
      if (parts.some((part) => part === '<taint>')) {
        return taintAbs('Array#join 包含不可信元素');
      }
      return constAbs(parts.join(sep));
    }

    if (callee.owner === 'Object' && (callee.method === 'keys' || callee.method === 'entries')) {
      const source = args[0];
      return { kind: 'arr', items: [], tainted: source?.kind === 'taint' || source?.kind === 'obj' && source.tainted };
    }

    return unknownAbs();
  }

  private absFromJson(value: unknown): Abs {
    if (value === null) return constAbs(null);
    if (typeof value === 'string' || typeof value === 'number' || typeof value === 'boolean') {
      return constAbs(value);
    }
    if (Array.isArray(value)) {
      return { kind: 'arr', items: value.map((item) => this.absFromJson(item)), tainted: false };
    }
    if (typeof value === 'object') {
      const props = new Map<string, Abs>();
      for (const [key, item] of Object.entries(value as Record<string, unknown>)) {
        props.set(key, this.absFromJson(item));
      }
      return { kind: 'obj', props, tainted: false };
    }
    return unknownAbs();
  }

  private evalNew(node: import('./ast.ts').NewExpressionNode, scope: Scope): Abs {
    if (node.callee.type === 'Identifier') {
      const binding = scope.lookup(node.callee.name);
      if (binding && binding.kind === 'gadget') {
        this.reportGadgetCall(binding, node);
        if (binding.gadget === 'function-ctor') return { kind: 'gadget', gadget: 'escaped-fn' };
      }
    }
    const calleeAbs = this.evalExpression(node.callee, scope);
    node.args.forEach((arg) => this.evalExpression(arg, scope));
    if (calleeAbs.kind === 'obj' && calleeAbs.builtin === 'Error') {
      return { kind: 'obj', props: new Map(), tainted: false, error: true };
    }
    return unknownAbs();
  }

  /* --------------------------- function bodies ------------------------- */

  private analyzeFunction(
    params: PatternNode[],
    body: BlockStatementNode | ExpressionNode,
    parentScope: Scope,
    node: FunctionExpressionNode | ArrowFunctionNode | FunctionDeclarationNode,
  ): Abs {
    if (this.analyzedFunctions.has(node)) {
      return { kind: 'function', node };
    }
    this.analyzedFunctions.add(node);
    const functionScope = new Scope(parentScope);
    params.forEach((param) => {
      this.bindPattern(param, taintAbs('函数参数（按不可信输入处理）'), functionScope);
    });
    if (body.type === 'BlockStatement') {
      this.execStatements(body.body, functionScope);
    } else {
      this.evalExpression(body, functionScope);
    }
    return { kind: 'function', node };
  }

  private collectAndAnalyzeFunctions(node: AstNode, scope: Scope): void {
    if (!node || typeof node !== 'object') return;
    if (node.type === 'FunctionDeclaration' || node.type === 'FunctionExpression' ||
        node.type === 'ArrowFunction') {
      this.analyzeFunction(node.params, node.body, scope, node);
    }
    for (const value of Object.values(node)) {
      if (Array.isArray(value)) {
        for (const item of value) {
          if (item && typeof item === 'object' && 'type' in item) {
            this.collectAndAnalyzeFunctions(item as AstNode, scope);
          }
        }
      } else if (value && typeof value === 'object' && 'type' in value) {
        this.collectAndAnalyzeFunctions(value as AstNode, scope);
      }
    }
  }
}
