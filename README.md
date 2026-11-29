# Federation v2 Query Planner and In-Memory Executor

零运行时依赖的 TypeScript Federation v2 风格查询规划与执行模拟库。它把一个查询编译成跨子图 DAG，并由内置内存执行器按 DAG 执行、批量合并实体、隐藏内部字段。

## 能力

- Supergraph 模型：复合/嵌套 `@key`、`@external`、`@requires`、`@provides`、`@shareable`。
- GraphQL 查询子集解析：别名、参数、变量、命名/内联 fragment、分片展开与冲突校验。
- 规划节点：`Fetch`、`Sequence`、`Parallel`、`Flatten`。
- 同路径、同子图、同实体类型的 Fetch 自动合并；数组中的实体按 key 去重后一次性 `_entities` 批处理。
- 无依赖的兄弟子图 Fetch 进入 `Parallel`。
- `@requires` 前置字段自动注入上游 Fetch，并递归校验环路。
- `@provides` 仅在声明它的具体父字段路径下短路；未提供字段仍回源。
- 最终响应按客户端原始 selection 投影，`@key`/`@requires` 注入字段不会泄漏。
- 不可达字段、缺少实体 key、循环 `@requires` 均抛出带错误码的异常。

## 快速开始

```ts
import {
  defineSupergraph,
  QueryPlanner,
  InMemoryExecutor,
} from "ps-47696c1af7";

const supergraph = defineSupergraph({
  subgraphs: [
    {
      name: "products",
      types: {
        Query: {
          fields: { topProducts: { type: "[Product!]!" } },
        },
        Product: {
          key: "upc",
          fields: {
            upc: "ID!",
            name: "String!",
            weight: "Float!",
            dimensions: "Dimensions!",
          },
        },
        Dimensions: {
          fields: { width: "Float!", height: "Float!" },
        },
      },
    },
    {
      name: "shipping",
      types: {
        Product: {
          key: "upc",
          fields: {
            upc: { type: "ID!", external: true },
            weight: { type: "Float!", external: true },
            dimensions: { type: "Dimensions", external: true },
            shippingCost: {
              type: "Float!",
              requires: "weight dimensions { width }",
            },
          },
        },
        Dimensions: {
          fields: {
            width: { type: "Float", external: true },
          },
        },
      },
    },
  ],
});

const data = {
  products: {
    Query: {
      topProducts: [
        { upc: "p1", name: "Desk", weight: 20, dimensions: { width: 2, height: 3 } },
      ],
    },
  },
  shipping: {
    Product: (representation: Record<string, any>) => ({
      shippingCost: representation.weight * representation.dimensions.width,
    }),
  },
};

const planner = new QueryPlanner(supergraph);
const plan = planner.plan(`
  {
    topProducts {
      name
      shippingCost
    }
  }
`);

const result = await new InMemoryExecutor(supergraph, data).execute(plan);
// { topProducts: [{ name: "Desk", shippingCost: 40 }] }
```

上游 `products` Fetch 会自动带上 `upc`、`weight`、`dimensions { width }`。最终投影只返回 `name` 与 `shippingCost`。

## 元数据声明

字段可以写成类型字符串，也可以写成对象：

```ts
{
  key: "organization { id } sku", // 复合 + 嵌套 key
  fields: {
    upc: "ID!",
    price: {
      type: "Float!",
      external: true,
      requires: "weight dimensions { width }",
      provides: "name",
      shareable: true,
    },
  },
}
```

- `key` 是单个声明；`keys: [{ fields: "upc" }, { fields: "sku" }]` 可声明多个候选 key。
- key 字符串内部以空格分隔复合字段，支持嵌套 selection。
- `requires` / `provides` 使用 Federation 的 fields selection 语法。
- `@external` 字段不直接对客户端提供解析能力，但可作为 key/requires 表示的一部分。

## 规划器

```ts
const planner = new QueryPlanner(supergraph);
const plan = planner.plan(query, { operationName, variables });
```

`plan()` 接受查询字符串、`QueryDocument` 或已规范化的 `NormalizedQuery`。

节点形态：

```ts
type PlanNode =
  | {
      kind: "Fetch";
      id: number;
      subgraph: string;
      path: string[];          // 响应中的绝对实体路径
      entity: boolean;
      typeName: string;
      selections: FieldNode[];
      representation: FieldNode[];
      keyFields: string[][];
      query: string;            // 可读的 GraphQL 模拟操作
    }
  | { kind: "Flatten"; path: string[]; node: PlanNode }
  | { kind: "Sequence"; nodes: PlanNode[] }
  | { kind: "Parallel"; nodes: PlanNode[] };
```

常用工具：

```ts
import { collectFetches, walkPlan, planToJSON } from "ps-47696c1af7";

collectFetches(plan); // 扁平化所有 Fetch
walkPlan(plan, (node) => {});
planToJSON(plan);
```

规划规则：

1. 根字段按拥有它的子图分组；不同根子图并行 Fetch。
2. 对象层字段按当前子图可解析性分组；同层同目标子图字段合并成一个实体 Fetch。
3. `@requires` 所需字段在进入目标子图前注入上游 selection 与 representation。
4. `@provides` 集合只附着在声明它的父字段产生的 child scope 上。
5. Fetch 单元形成依赖 DAG；调度器按拓扑层输出 `Sequence`/`Parallel`，非根 Fetch 包在 `Flatten` 中。

## 内存执行器

```ts
const executor = new InMemoryExecutor(supergraph, data);
const result = await executor.execute(plan, {
  variables: { id: "p1" },
  onFetch(trace) {
    // trace.representations / trace.uniqueRepresentationCount
  },
});
```

也可以一步执行：

```ts
const result = await executor.executeQuery(`{ topProducts { name } }`);

// 或
import { executeQuery } from "ps-47696c1af7";
await executeQuery(supergraph, data, query);
```

### 数据约定

- 每个子图数据是 `Record<string, unknown>`。
- `Query` 是根字段对象或返回根字段对象的函数。
- 实体类型表可以是记录数组，也可以是 `representation => record | null` 函数。
- 记录中的字段值可为普通值或 resolver 函数：

```ts
{
  Product: (representation) => ({
    shippingCost: representation.weight * representation.dimensions.width,
  }),
}
```

数组表按规划出的实体 key 匹配；函数表直接接收去重后的 representation。

实体 Fetch 的执行顺序：

1. 沿绝对路径收集所有实体对象（自动展开数组）。
2. 按 `keyFields` 构造去重后的 representation 列表。
3. 调用目标子图 `_entities` 模拟解析。
4. 把每个返回实体合并回所有相同 key 的源对象。
5. 用客户端原始 selection 投影最终响应。

## 错误码

```ts
try {
  planner.plan(query);
} catch (error) {
  if (error instanceof PlanningError) {
    error.code; // "UNREACHABLE_FIELD" | "REQUIRES_CYCLE"
  }
}
```

- `INVALID_SUPERGRAPH`：元数据、key、requires/provides 字段路径非法。
- `INVALID_QUERY`：查询语法、fragment、字段冲突或 selection 形态非法。
- `UNREACHABLE_FIELD`：字段没有合法子图路径、目标子图没有可解析 key，或 required 字段不可获得。
- `REQUIRES_CYCLE`：字段级或 Fetch DAG 级 `@requires` 环路。
- `EXECUTION_ERROR`：内存数据缺失或实体表配置错误。

## 开发与测试

```bash
npm test        # 编译测试代码并运行 node:test
npm run typecheck
npm run build   # 生成 dist/ JavaScript + .d.ts
```

测试覆盖：

- 嵌套 `@requires` 注入与输出隐藏；
- `@provides` 精确路径短路，以及未提供字段回源；
- 多子图 `Parallel` 与数组实体去重批处理；
- 复合/嵌套 key 的 representation 传递；
- 循环 `@requires`、不可达字段报错；
- fragment 展开、别名与多根子图并行。
