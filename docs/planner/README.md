# Planner: binder and logical planner

Module: `planner` · Headers: `src/planner/include/planner/` · Depends on: `parser`,
`catalog`, `access_method_schema`, and `execution` (only the physical planner uses it)

```
SQL ─▶ parser ─▶ AST ─▶ Binder ─▶ BoundStatement ─▶ logical planner ─▶ LogicalPlan
                           │
                           └─ CatalogReader (tables looked up by name)
                                            │
                                            ▼
                    optimizeLogical ─▶ planPhysical ─▶ execution::AbstractPlanNode ─▶ executors
```

## Why a binder, and why it comes first

The parser records what was *written*. `id` is a name, `1` is an integer of unknown
width, `FROM users` may name nothing. Deciding what a statement *means* needs the
catalog. That work is the **binder's**, and it runs before the logical planner for
three reasons:

- A logical plan is only useful with resolved names. Output schemas, `*` expansion,
  type checks, and "which side of the join does this column come from" all need them.
  Predicate pushdown and join reordering cannot work on bare strings.
- It splits failure from structure. Every semantic error is raised in one place, so the
  logical planner that follows cannot fail and is a plain tree builder.
- The physical layer already expects resolved input: `ColumnValueExpression` takes
  ordinals and plan nodes take a `TableRef`.

The binder and logical planner share one library, but the binder is its own class and
its output (`BoundStatement`) is its own type.

## Binder (`binder.h`)

`Binder::bind(const parser::Statement&)` returns a `PlanResult<BoundStatement>`.

- Tables are looked up through `CatalogReader` (`SystemCatalogReader` in production, a
  fake in tests). Each distinct table is looked up **once per statement**, since a
  catalog lookup is a full scan of `dabbadb_tables`/`dabbadb_columns`.
- An alias hides the real table name (`FROM users u` makes `users.id` an error).
  Duplicate names/aliases in one FROM are `DuplicateAlias`. An unqualified column
  present in two tables is `AmbiguousColumn`, never a guess. An `ON` clause sees only
  the tables up to its own join.
- `*` and `t.*` are expanded into one item per column.
- **Types.** An integer literal is `INT32` if it fits, else `INT64`. Arithmetic needs
  numerics and promotes to the wider type. `AND`/`OR`/`NOT` need `BOOLEAN`. A
  comparison needs both sides in one category (numeric / boolean / string).
  `WHERE` and `ON` must be `BOOLEAN`.
- **Storing a value** (INSERT, UPDATE SET) needs the same category, and also refuses
  conversions the executor would do silently and lossily: `DOUBLE` into an integer
  column, and a *non-constant* `INT64` into `INT32`. A *constant* is range-checked
  instead (`INT32` range, string length against `CHAR`/`VARCHAR` width).
- **Constant folding.** `INSERT ... VALUES` may only hold constants, and they are
  evaluated at bind time to the exact `Value` alternative the column stores. Constant
  `SET` values are folded the same way. Plan-time evaluation reports overflow and
  division by zero (integer or floating) as `InvalidValue`; `AND`/`OR` short-circuit
  like the executor, so `FALSE AND 1/0 = 1` is accepted.

Errors are `PlanError { kind, message, pos }`; `pos` is the SQL position of the
offending node, so they print like parse errors (`1:8: ...`).

## Logical plan (`logical_plan.h`, `logical_expr.h`)

| Node | Children | Notes |
|---|---|---|
| `Scan` | 0 | holds the catalog `TableInfo`; `relation` = position in FROM |
| `Filter` | 1 | BOOLEAN predicate; output = child's |
| `Project` | 1 | one expression + name per output column |
| `Join` | 2 | `Inner` with a condition, or `Cross`; output = left ++ right |
| `Distinct` | 1 | output = child's |
| `Aggregate` | 1 | output = one column per group key, then one per aggregate call. A key that is a plain column keeps its `ColumnId`; any other key and every aggregate gets a synthetic `ColumnId{GROUPED_RELATION, position}` and the name `key<i>` / `agg<i>`. With no keys the input is one group. Predicate pushdown treats it as a barrier; projection pushdown prunes the input to what the keys and arguments read |
| `Sort` | 1 | output = child's; keys are expressions with a direction. Not produced by the binder yet (`ORDER BY` is unparsed); predicate pushdown passes filters through it and projection pushdown keeps its key columns |
| `Insert` | 0 | rows already folded and coerced |
| `Update` | 1 | `Scan`, optionally under a `Filter`; assignments by column ordinal |
| `Delete` | 1 | same child shape as `Update` |
| `CreateTable` / `DropTable` | 0 | `no_op` set for `IF [NOT] EXISTS` that does nothing |

Two deliberate differences from the physical plan:

- **No positions.** A column reference is a `ColumnId { relation, ordinal }`, the
  base-table column it reads, not an index into a child's output. A rewrite that
  moves a predicate never has to renumber anything. Turning ids into positions is the
  physical planner's job (`LogicalColumn::source` tells it where a column came from).
- **No algorithms.** `Join` is not nested-loop-vs-hash; `Scan` is not "sequential".

Shapes, as built by `planLogical()`:

```
SELECT   Distinct?( Project( Filter?[HAVING]( Aggregate?( Filter?[WHERE]( Join( ... Join( Scan, Scan ) ... ) ) ) ) ) )
         (Aggregate and the HAVING filter exist only with GROUP BY, an aggregate call or HAVING)
UPDATE   Update( Filter?( Scan ) )        DELETE   Delete( Filter?( Scan ) )
```

A SELECT always has a Project, even for `SELECT *`. `FROM a, b, c` is `((a x b) x c)`.
`toString(const LogicalPlan&)` prints an S-expression (see tests for examples).

## Optimizer (`logical_optimizer.h`)

`optimizeLogical(plan)` runs the rules of `LogicalOptimizer::standard()` in order. A rule
is an `OptimizerRule` (`apply(plan) -> plan`); add new ones to `standard()`.

- **`PredicatePushdown`** splits a filter on its top-level `AND`s and sinks each piece to
  the lowest node that has its columns. Pieces spanning both sides of a join become the
  join condition, so `FROM a, b WHERE a.x = b.y` turns a cross join into an inner join.
  An `OR` is never split; nothing crosses a `Project` or `Distinct`.
- **`ProjectionPushdown`** puts a `Project` of just the needed columns over any join input
  that produces more. The top `Project` and Update/Delete plans are never changed, and a
  plan with no join is left alone.

Rules are idempotent and keep the plan's output columns. `planStatement` does not call the
optimizer, so it still returns the literal plan.

## Physical planner (`physical_planner.h`)

`planPhysical(const LogicalPlan&)` returns a `storage::Result<AbstractPlanNode::Ref>`.

| Logical | Physical |
|---|---|
| `Scan` | `SeqScanPlanNode` |
| `Filter` / `Project` | `FilterPlanNode` / `ProjectPlanNode` |
| `Join` | `NestedLoopJoinPlanNode` (null predicate for a cross join) |
| `Insert` / `Update` / `Delete` / `CreateTable` | the node of the same name |

- **Positions.** A `ColumnId` becomes an ordinal by finding the column of the child's
  output whose `source` matches it.
- **Unique names.** If the right side of a join shares a column name with the left, a
  `Project` renames the clashing right-hand columns to `qualifier.name`. The user's own
  output names are never changed, so `SELECT id, id` fails with `SchemaInvalid`.
- Unary minus becomes `x * -1`.
- A NULL result (with OK status) means nothing to run: `CREATE TABLE IF NOT EXISTS` of an
  existing table, or `DROP TABLE IF EXISTS` of a missing one.
- `SELECT DISTINCT` and dropping an existing table fail with `PlanInvalid`: `execution`
  has no distinct operator and `SystemCatalog` has no drop.
- `AFFECTED_ROWS_COLUMN` is duplicated from `execution/plan_common.h`; the physical
  planner's tests keep the two in step.

## Tests

`tests/planner/`, using a `FakeCatalog` (in-memory) plus one suite against a real
`SystemCatalog` (`catalog_test.cpp`): `expression_test` (typing, resolution, folding),
`select_test` (shapes, joins, aliases, ambiguity), `dml_test`, `ddl_test`,
`optimizer_test` (both rules and the pipeline), `physical_planner_test` (node shapes, plus
SQL run against a real database comparing optimised and unoptimised results).
