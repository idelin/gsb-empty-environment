import assert from "node:assert/strict";
import test from "node:test";

import {
  InMemoryExecutor,
  PlanningError,
  QueryPlanner,
  collectFetches,
  defineSupergraph,
  parseQuery,
  validateQuery,
  walkPlan,
  type FetchPlan,
  type FlattenPlan,
  type ParallelPlan,
  type PlanNode,
} from "../src/index.ts";

function findFetch(plan: PlanNode, subgraph: string): FetchPlan {
  const fetch = collectFetches(plan).find((candidate) => candidate.subgraph === subgraph);
  assert.ok(fetch, `Expected a fetch for ${subgraph}.`);
  return fetch;
}

function selectionHas(fetch: FetchPlan, path: string[]): boolean {
  let current = fetch.selections;
  for (const segment of path) {
    const field = current.find((candidate) => candidate.name === segment);
    if (!field) {
      return false;
    }
    current = field.selectionSet.filter((selection) => selection.kind === "Field");
  }
  return true;
}

function collectFlattenPaths(plan: PlanNode): string[][] {
  const paths: string[][] = [];
  walkPlan(plan, (node) => {
    if (node.kind === "Flatten") {
      paths.push(node.path);
    }
  });
  return paths;
}

test("@requires recursively injects nested prerequisites and hides them from the response", async () => {
  const supergraph = defineSupergraph({
    subgraphs: [
      {
        name: "products",
        types: {
          Query: {
            fields: {
              topProducts: { type: "[Product!]!" },
            },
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
            fields: {
              width: "Float!",
              height: "Float!",
            },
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
          { upc: "p2", name: "Chair", weight: 10, dimensions: { width: 4, height: 2 } },
        ],
      },
    },
    shipping: {
      Product: (representation: Record<string, any>) => ({
        upc: representation.upc,
        shippingCost: representation.weight * representation.dimensions.width,
      }),
    },
  };

  const plan = new QueryPlanner(supergraph).plan(`
    query {
      topProducts {
        name
        shippingCost
      }
    }
  `);
  const productsFetch = findFetch(plan, "products");
  const shippingFetch = findFetch(plan, "shipping");

  assert.equal(productsFetch.path.length, 0);
  assert.ok(selectionHas(productsFetch, ["topProducts", "name"]));
  assert.ok(selectionHas(productsFetch, ["topProducts", "weight"]));
  assert.ok(selectionHas(productsFetch, ["topProducts", "dimensions", "width"]));
  assert.ok(!selectionHas(productsFetch, ["topProducts", "shippingCost"]));
  assert.equal(shippingFetch.entity, true);

  const traces: Array<{ representations: Record<string, unknown>[]; unique: number }> = [];
  const executor = new InMemoryExecutor(supergraph, data);
  const result = await executor.execute(plan, {
    onFetch: (trace) => {
      if (trace.subgraph === "shipping") {
        traces.push({
          representations: trace.representations,
          unique: trace.uniqueRepresentationCount,
        });
      }
    },
  });

  assert.deepEqual(result, {
    topProducts: [
      { name: "Desk", shippingCost: 40 },
      { name: "Chair", shippingCost: 40 },
    ],
  });
  assert.equal(traces.length, 1);
  assert.deepEqual(traces[0].representations[0], {
    upc: "p1",
    weight: 20,
    dimensions: { width: 2 },
  });
});

test("@provides skips the remote jump only on the exact provided parent path", async () => {
  const supergraph = defineSupergraph({
    subgraphs: [
      {
        name: "products",
        types: {
          Query: {
            fields: {
              topProducts: { type: "[Product!]!" },
            },
          },
          Product: {
            key: "upc",
            fields: {
              upc: "ID!",
              name: "String!",
              weight: "Float!",
            },
          },
        },
      },
      {
        name: "reviews",
        types: {
          Query: {
            fields: {
              topReviews: { type: "[Review!]!" },
            },
          },
          Review: {
            key: "id",
            fields: {
              id: "ID!",
              body: "String!",
              product: { type: "Product!", provides: "name" },
            },
          },
          Product: {
            key: "upc",
            fields: {
              upc: { type: "ID!", external: true },
              name: { type: "String!", external: true },
              weight: { type: "Float!", external: true },
            },
          },
        },
      },
    ],
  });

  const data = {
    products: {
      Query: {
        topProducts: [{ upc: "p1", name: "Lamp", weight: 5 }],
      },
      Product: [{ upc: "p1", name: "Lamp", weight: 5 }],
    },
    reviews: {
      Query: {
        topReviews: [
          {
            id: "r1",
            body: "Excellent",
            product: { upc: "p1", name: "Lamp from review reference" },
          },
        ],
      },
    },
  };

  const planner = new QueryPlanner(supergraph);
  const providedPlan = planner.plan(`{ topReviews { product { name } } }`);
  assert.equal(collectFetches(providedPlan).length, 1);
  assert.equal(collectFetches(providedPlan)[0].subgraph, "reviews");

  const executor = new InMemoryExecutor(supergraph, data);
  const providedResult = await executor.execute(providedPlan);
  assert.deepEqual(providedResult, {
    topReviews: [{ product: { name: "Lamp from review reference" } }],
  });

  const partialProvidedPlan = planner.plan(`{ topReviews { product { name weight } } }`);
  const partialFetches = collectFetches(partialProvidedPlan);
  assert.deepEqual(
    partialFetches.map((fetch) => fetch.subgraph).sort(),
    ["products", "reviews"],
  );
  assert.ok(
    selectionHas(findFetch(partialProvidedPlan, "reviews"), ["topReviews", "product", "name"]),
  );
  assert.ok(
    selectionHas(findFetch(partialProvidedPlan, "reviews"), ["topReviews", "product", "upc"]),
  );
  assert.ok(
    !selectionHas(findFetch(partialProvidedPlan, "reviews"), ["topReviews", "product", "weight"]),
  );
  assert.deepEqual(await executor.execute(partialProvidedPlan), {
    topReviews: [
      {
        product: {
          name: "Lamp from review reference",
          weight: 5,
        },
      },
    ],
  });

  const nonProvidedPlan = planner.plan(`{ topProducts { name } }`);
  assert.equal(collectFetches(nonProvidedPlan).length, 1);
  assert.equal(collectFetches(nonProvidedPlan)[0].subgraph, "products");
  assert.deepEqual(await executor.execute(nonProvidedPlan), {
    topProducts: [{ name: "Lamp" }],
  });
});

test("independent sibling subgraphs are parallel and array entities are coalesced", async () => {
  const supergraph = defineSupergraph({
    subgraphs: [
      {
        name: "products",
        types: {
          Query: {
            fields: {
              topProducts: { type: "[Product!]!" },
            },
          },
          Product: {
            key: "upc",
            fields: {
              upc: "ID!",
              name: "String!",
            },
          },
        },
      },
      {
        name: "reviews",
        types: {
          Product: {
            key: "upc",
            fields: {
              upc: { type: "ID!", external: true },
              reviews: { type: "[Review!]!" },
            },
          },
          Review: {
            key: "id",
            fields: {
              id: "ID!",
              body: "String!",
            },
          },
        },
      },
      {
        name: "ratings",
        types: {
          Product: {
            key: "upc",
            fields: {
              upc: { type: "ID!", external: true },
              rating: "Float!",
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
          { upc: "p1", name: "Desk one" },
          { upc: "p2", name: "Chair" },
          { upc: "p1", name: "Desk duplicate" },
        ],
      },
    },
    reviews: {
      Product: (representation: Record<string, any>) => ({
        upc: representation.upc,
        reviews:
          representation.upc === "p1"
            ? [
                { id: "r1", body: "Solid" },
                { id: "r2", body: "Sturdy" },
              ]
            : [{ id: "r3", body: "Comfortable" }],
      }),
    },
    ratings: {
      Product: (representation: Record<string, any>) => ({
        upc: representation.upc,
        rating: representation.upc === "p1" ? 4.5 : 4,
      }),
    },
  };

  const plan = new QueryPlanner(supergraph).plan(`
    {
      topProducts {
        name
        reviews { body }
        rating
      }
    }
  `);

  const fetches = collectFetches(plan);
  assert.equal(fetches.filter((fetch) => fetch.subgraph === "reviews").length, 1);
  assert.equal(fetches.filter((fetch) => fetch.subgraph === "ratings").length, 1);

  let parallel: ParallelPlan | undefined;
  walkPlan(plan, (node) => {
    if (node.kind === "Parallel" && node.nodes.length >= 2) {
      parallel = node;
    }
  });
  assert.ok(parallel, "Expected independent reviews/ratings fetches in a Parallel node.");
  const parallelChildren = parallel!.nodes.map((node) => (node as FlattenPlan).kind);
  assert.deepEqual(parallelChildren, ["Flatten", "Flatten"]);
  assert.deepEqual(
    collectFlattenPaths(plan).filter((path) => path.join(".") === "topProducts"),
    [["topProducts"], ["topProducts"]],
  );

  const traces: Record<string, { representations: number; unique: number }> = {};
  const result = await new InMemoryExecutor(supergraph, data).execute(plan, {
    onFetch: (trace) => {
      if (trace.entity) {
        traces[trace.subgraph] = {
          representations: trace.representationCount,
          unique: trace.uniqueRepresentationCount,
        };
      }
    },
  });

  assert.deepEqual(traces.reviews, { representations: 3, unique: 2 });
  assert.deepEqual(traces.ratings, { representations: 3, unique: 2 });
  assert.deepEqual(result, {
    topProducts: [
      {
        name: "Desk one",
        reviews: [
          { body: "Solid" },
          { body: "Sturdy" },
        ],
        rating: 4.5,
      },
      {
        name: "Chair",
        reviews: [{ body: "Comfortable" }],
        rating: 4,
      },
      {
        name: "Desk duplicate",
        reviews: [
          { body: "Solid" },
          { body: "Sturdy" },
        ],
        rating: 4.5,
      },
    ],
  });
});

test("composite and nested @key fields survive entity representation handoff", async () => {
  const supergraph = defineSupergraph({
    subgraphs: [
      {
        name: "catalog",
        types: {
          Query: {
            fields: {
              products: { type: "[Product!]!" },
            },
          },
          Product: {
            key: "organization { id } sku",
            fields: {
              organization: "Organization!",
              sku: "String!",
              name: "String!",
            },
          },
          Organization: {
            fields: {
              id: "ID!",
            },
          },
        },
      },
      {
        name: "inventory",
        types: {
          Product: {
            key: "organization { id } sku",
            fields: {
              organization: { type: "Organization!", external: true },
              sku: { type: "String!", external: true },
              stock: "Int!",
            },
          },
          Organization: {
            fields: {
              id: { type: "ID!", external: true },
            },
          },
        },
      },
    ],
  });

  const data = {
    catalog: {
      Query: {
        products: [
          { organization: { id: "org-1" }, sku: "A-1", name: "Widget" },
          { organization: { id: "org-2" }, sku: "B-2", name: "Gadget" },
        ],
      },
    },
    inventory: {
      Product: (representation: Record<string, any>) => ({
        stock: representation.organization.id === "org-1" ? 9 : 4,
      }),
    },
  };

  const plan = new QueryPlanner(supergraph).plan(`{ products { name stock } }`);
  assert.ok(selectionHas(findFetch(plan, "catalog"), ["products", "organization", "id"]));
  assert.ok(selectionHas(findFetch(plan, "catalog"), ["products", "sku"]));

  const result = await new InMemoryExecutor(supergraph, data).execute(plan);
  assert.deepEqual(result, {
    products: [
      { name: "Widget", stock: 9 },
      { name: "Gadget", stock: 4 },
    ],
  });
});

test("cyclic @requires and unreachable fields fail explicitly", () => {
  const cyclic = defineSupergraph({
    subgraphs: [
      {
        name: "a",
        types: {
          Query: { fields: { topProducts: { type: "[Product!]!" } } },
          Product: {
            key: "upc",
            fields: {
              upc: "ID!",
              price: { type: "Float!", requires: "weight" },
              weight: { type: "Float!", external: true },
            },
          },
        },
      },
      {
        name: "b",
        types: {
          Product: {
            key: "upc",
            fields: {
              upc: { type: "ID!", external: true },
              weight: { type: "Float!", requires: "price" },
              price: { type: "Float!", external: true },
            },
          },
        },
      },
    ],
  });

  assert.throws(
    () => new QueryPlanner(cyclic).plan(`{ topProducts { price } }`),
    (error: unknown) =>
      error instanceof PlanningError &&
      error.code === "REQUIRES_CYCLE" &&
      /cyclic/i.test(error.message),
  );

  const unreachable = defineSupergraph({
    subgraphs: [
      {
        name: "a",
        types: {
          Query: { fields: { topProducts: { type: "[Product!]!" } } },
          Product: {
            key: "upc",
            fields: {
              upc: "ID!",
              ghost: { type: "String", external: true },
            },
          },
        },
      },
    ],
  });

  assert.throws(
    () => new QueryPlanner(unreachable).plan(`{ topProducts { ghost } }`),
    (error: unknown) =>
      error instanceof PlanningError &&
      error.code === "UNREACHABLE_FIELD" &&
      /no reachable subgraph/i.test(error.message),
  );
});

test("query parser expands fragments and preserves aliases", () => {
  const document = parseQuery(`
    query ProductPage {
      topProducts {
        ...ProductFields
        priceAlias: name
      }
    }
    fragment ProductFields on Product {
      name
      upc
    }
  `);
  const normalized = validateQuery(document);
  assert.equal(normalized.name, "ProductPage");
  assert.deepEqual(
    normalized.selections[0].selectionSet.map((selection) =>
      selection.kind === "Field" ? selection.alias ?? selection.name : "fragment",
    ),
    ["name", "upc", "priceAlias"],
  );
});

test("independent root subgraphs plan in parallel and aliases survive projection", async () => {
  const supergraph = defineSupergraph({
    subgraphs: [
      {
        name: "catalog",
        types: {
          Query: {
            fields: {
              productCount: "Int!",
            },
          },
        },
      },
      {
        name: "reviews",
        types: {
          Query: {
            fields: {
              reviewCount: "Int!",
            },
          },
        },
      },
    ],
  });

  const plan = new QueryPlanner(supergraph).plan(`
    {
      products: productCount
      reviews: reviewCount
    }
  `);
  assert.equal(plan.kind, "Parallel");
  assert.equal(collectFetches(plan).length, 2);

  const result = await new InMemoryExecutor(supergraph, {
    catalog: { Query: { productCount: 12 } },
    reviews: { Query: { reviewCount: 34 } },
  }).execute(plan);

  assert.deepEqual(result, { products: 12, reviews: 34 });
});

test("@shareable fields keep the current subgraph and avoid a redundant hop", () => {
  const supergraph = defineSupergraph({
    subgraphs: [
      {
        name: "catalog",
        types: {
          Query: { fields: { topProducts: { type: "[Product!]!" } } },
          Product: {
            key: "upc",
            fields: {
              upc: "ID!",
              name: { type: "String!", shareable: true },
            },
          },
        },
      },
      {
        name: "search",
        types: {
          Product: {
            key: "upc",
            fields: {
              upc: { type: "ID!", external: true },
              name: { type: "String!", shareable: true },
            },
          },
        },
      },
    ],
  });

  assert.equal(
    supergraph.getFieldDefinition("search", "Product", "name")?.shareable,
    true,
  );
  const plan = new QueryPlanner(supergraph).plan(`{ topProducts { name } }`);
  assert.equal(collectFetches(plan).length, 1);
  assert.equal(collectFetches(plan)[0].subgraph, "catalog");
});

test("recursive @requires closure orders prerequisite subgraphs before the consumer", async () => {
  const supergraph = defineSupergraph({
    subgraphs: [
      {
        name: "catalog",
        types: {
          Query: { fields: { topProducts: { type: "[Product!]!" } } },
          Product: {
            key: "upc",
            fields: {
              upc: "ID!",
              name: "String!",
            },
          },
        },
      },
      {
        name: "regions",
        types: {
          Product: {
            key: "upc",
            fields: {
              upc: { type: "ID!", external: true },
              name: { type: "String!", external: true },
              region: { type: "String!", requires: "name" },
            },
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
              region: { type: "String!", external: true },
              shippingCost: { type: "Float!", requires: "region" },
            },
          },
        },
      },
    ],
  });

  const plan = new QueryPlanner(supergraph).plan(`{ topProducts { shippingCost } }`);
  const fetches = collectFetches(plan);
  assert.deepEqual(fetches.map((fetch) => fetch.subgraph), ["catalog", "regions", "shipping"]);
  assert.ok(selectionHas(findFetch(plan, "catalog"), ["topProducts", "name"]));
  assert.ok(
    findFetch(plan, "regions").representation.some((field) => field.name === "name"),
  );
  assert.ok(
    findFetch(plan, "shipping").representation.some((field) => field.name === "region"),
  );

  const result = await new InMemoryExecutor(supergraph, {
    catalog: {
      Query: { topProducts: [{ upc: "p1", name: "Desk" }] },
    },
    regions: {
      Product: (representation: Record<string, any>) => ({
        region: representation.name === "Desk" ? "US" : "OTHER",
      }),
    },
    shipping: {
      Product: (representation: Record<string, any>) => ({
        shippingCost: representation.region === "US" ? 10 : 99,
      }),
    },
  }).execute(plan);

  assert.deepEqual(result, { topProducts: [{ shippingCost: 10 }] });
});
