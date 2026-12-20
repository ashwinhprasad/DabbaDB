# Physical Plan Nodes

Module: `execution` · Headers:
[abstract_plan_node.h](/src/execution/include/execution/plans/abstract_plan_node.h),
[seq_scan_plan_node.h](/src/execution/include/execution/plans/seq_scan_plan_node.h),
[filter_plan_node.h](/src/execution/include/execution/plans/filter_plan_node.h),
[project_plan_node.h](/src/execution/include/execution/plans/project_plan_node.h),
[insert_plan_node.h](/src/execution/include/execution/plans/insert_plan_node.h),
[update_plan_node.h](/src/execution/include/execution/plans/update_plan_node.h),
[delete_plan_node.h](/src/execution/include/execution/plans/delete_plan_node.h),
[plan_common.h](/src/execution/include/execution/plan_common.h)
· Depends on: `catalog`, `access_method_schema`, `storage_common`

A plan node describes *what* to do; an executor is the running machine that does
it. With no optimizer yet, that split may look like ceremony — it is not. A plan
node is immutable, cheap to construct, and re-executable; an executor holds a
cursor, an open `TableHeap`, and possibly a buffer of RIDs. Keeping them apart is
what makes `init()`-rewind meaningful, and what a future plan rewriter would need.

It also puts every fallible check in one place. Plan construction is where a bad
query is rejected, which is why the executors themselves are so short.

## A plan tree

`SELECT name FROM users WHERE balance > 100.0`:

```
                      ┌─────────────────────────────────┐
                      │  ProjectPlanNode                 │
                      │    exprs  = [ #1 (name) ]        │
                      │    output = { name VARCHAR(32) } │
                      └───────────────┬─────────────────┘
                                      │ child
                                      ▼
                      ┌─────────────────────────────────┐
                      │  FilterPlanNode                  │
                      │    predicate = (#2 > 100.0)      │
                      │    output    = <child's schema>  │
                      └───────────────┬─────────────────┘
                                      │ child
                                      ▼
                      ┌─────────────────────────────────┐
                      │  SeqScanPlanNode                 │
                      │    table  = "users"              │
                      │    output = { id, name,          │
                      │               balance, active }  │
                      └─────────────────────────────────┘
```

## AbstractPlanNode

```cpp
enum class PlanNodeType { SeqScan, Filter, Project, Insert, Update, Delete, NestedLoopJoin, CreateTable };

class AbstractPlanNode {
public:
    using Ref = std::unique_ptr<AbstractPlanNode>;

    virtual ~AbstractPlanNode() = default;

    virtual PlanNodeType type() const = 0;

    const access_method::Schema& outputSchema() const;
    std::size_t                  childCount() const;
    const AbstractPlanNode*      childAt(std::size_t index) const;
};
```

`PlanNodeType` is a tag rather than RTTI: `buildExecutor()` switches on it and
`static_cast`s. A closed set of node types is exactly what an enum is for, and the
switch turns a forgotten node type into a compiler warning.

Children are held in a `std::vector` even though no node here has more than one.
That is the shape a join needs, and it lets `buildExecutor()` recurse without
knowing any node's arity.

**LIFETIME:** the plan tree must outlive the executor tree built from it.
Executors hold raw pointers into it, and into the expression trees it owns.

## Public API

| Node | Children | Key fields | Emits |
|---|---|---|---|
| `SeqScanPlanNode` | 0 | `table()` | every live row of the table, with its real `RID` |
| `FilterPlanNode` | 1 | `predicate()` | the child tuples that evaluate `true`, RID intact |
| `ProjectPlanNode` | 1 | `expressions()` | one computed row per input tuple, RID cleared |
| `InsertPlanNode` | 0 or 1 | `table()`, `rows()` | one `affected_rows` row |
| `UpdatePlanNode` | 1 | `table()`, `setClauses()` | one `affected_rows` row |
| `DeletePlanNode` | 1 | `table()` | one `affected_rows` row |
| `CreateTablePlanNode` | 0 | `tableName()`, `tableSchema()` | one `affected_rows` row (always 0) |
| `NestedLoopJoinPlanNode` | 2 | `predicate()`, `blockSize()` | every left/right pair satisfying the predicate, RID cleared |

### SeqScanPlanNode

```cpp
static storage::Result<AbstractPlanNode::Ref>
    create(catalog::SystemCatalog& catalog, const std::string& table_name);
static storage::Result<AbstractPlanNode::Ref> create(TableRef table);

const TableRef& table() const;
```

The only leaf node. `create` resolves the name through the catalog once and stores
the result as a `TableRef`; the second overload exists for an `UPDATE` or `DELETE`
planner, which needs the same `TableRef` for its own node and should not pay for a
second catalog scan.

### FilterPlanNode

```cpp
static storage::Result<AbstractPlanNode::Ref>
    create(AbstractPlanNode::Ref child, AbstractExpression::Ref predicate);

const AbstractExpression* predicate() const;
```

Output schema is a copy of the child's — a filter never changes a tuple's shape,
and it passes the RID through, which is what lets `SeqScan → Filter → Delete`
work.

### ProjectPlanNode

```cpp
static storage::Result<AbstractPlanNode::Ref>
    create(AbstractPlanNode::Ref                child,
           std::vector<AbstractExpression::Ref> expressions,
           std::vector<std::string>             aliases);

const std::vector<AbstractExpression::Ref>& expressions() const;
```

One alias per expression. Any expression works, not just column references —
`SELECT 1, balance > 100, balance * 2` is expressible today.

### NestedLoopJoinPlanNode

```cpp
static storage::Result<access_method::Schema>
    joinSchema(const access_method::Schema& left, const access_method::Schema& right);
static storage::Result<AbstractPlanNode::Ref>
    create(AbstractPlanNode::Ref left, AbstractPlanNode::Ref right,
           AbstractExpression::Ref predicate, std::size_t block_size = 128);
```

Inner join only. Child 0 is the outer (left) input, child 1 the inner (right). The
output schema is the left columns followed by the right columns, and the predicate
is bound against that combined schema -- call `joinSchema()` first to build it. A
null predicate is a cross join.

Column names must be unique across both sides; a clash fails with `SchemaInvalid`.
Put an aliasing `Project` under one side to resolve it (this is also how a
self-join is written). `PlanInvalid` for a null child or zero block size,
`TypeMismatch` for a non-`BOOLEAN` predicate. A joined tuple has no RID, so
Update and Delete reject a join beneath them.

### SortPlanNode

```cpp
struct SortKey { AbstractExpression::Ref expression; bool ascending = true; };
static storage::Result<AbstractPlanNode::Ref>
    create(AbstractPlanNode::Ref child, std::vector<SortKey> keys,
           std::size_t run_size = 1024, std::size_t merge_fan_in = 8);
```

Orders the child's tuples by `keys`, first key most significant; the sort is stable.
The output schema is the child's and RIDs pass through. `run_size` is the number of
tuples held in memory at once (and the size of each output batch); `merge_fan_in` is
the number of runs merged per pass. `PlanInvalid` for a null child, no keys, a null
key, `run_size < 1` or `merge_fan_in < 2`. See `SortExecutor` in
[executors.md](executors.md).

### GroupByPlanNode

```cpp
enum class AggregateKind { CountStar, Count, Sum, Min, Max, Avg };
struct GroupKey      { AbstractExpression::Ref expression; std::string name; };
struct AggregateSpec { AggregateKind kind; AbstractExpression::Ref argument; std::string name; };
static storage::Result<AbstractPlanNode::Ref>
    create(AbstractPlanNode::Ref child, std::vector<GroupKey> keys,
           std::vector<AggregateSpec> aggregates,
           std::size_t run_size = 1024, std::size_t merge_fan_in = 8);
```

Groups the child's tuples by `keys` and computes `aggregates` per group. The output
schema is one column per key followed by one per aggregate, in ascending key order.

| Aggregate | Output type |
|---|---|
| `COUNT(*)`, `COUNT(x)` | `INT64` |
| `SUM(x)` | `INT64` for an `INT32`/`INT64` argument, `DOUBLE` for a `DOUBLE` one |
| `AVG(x)` | `DOUBLE` |
| `MIN(x)`, `MAX(x)` | the argument's own type and length (strings included) |

**It is sort-based and reuses `SortPlanNode`.** When there are keys, `create()` wraps
the child in a `SortPlanNode` on (clones of) the key expressions, so the tree is
`GroupBy(Sort(child))`; `run_size` and `merge_fan_in` are handed to that sort. With no
keys (`SELECT COUNT(*) FROM t`) there is nothing to sort and the child is one group.
`AbstractExpression` gained a `clone()` for this.

`PlanInvalid` for a null child, no keys and no aggregates, a null expression, a missing
argument (or one on `COUNT(*)`), `run_size < 1` or `merge_fan_in < 2`; `TypeMismatch`
for `SUM`/`AVG` of a non-numeric argument; `SchemaInvalid` for clashing output names.
See `GroupByExecutor` in [executors.md](executors.md).

### CreateTablePlanNode

```cpp
static storage::Result<AbstractPlanNode::Ref>
    create(std::string table_name, std::vector<access_method::Column> columns);

const std::string&           tableName()   const;
const std::string&           fileName()    const;   // "table_" + tableName()
const access_method::Schema& tableSchema() const;
```

DDL as a plan. A leaf node; the table itself is created and registered when the
executor first runs. The name becomes part of a file name, so `create` accepts only
`[A-Za-z0-9_]`, at most `MAX_TABLE_NAME_LENGTH` (53) characters -- the longest that
still fits the page directory's file registry once `table_` is prepended. Anything
else is `PlanInvalid`; a bad column list is `SchemaInvalid`. Whether the name is
already taken is only known at run time (`DuplicateTable`).

### InsertPlanNode

```cpp
// INSERT ... VALUES
static storage::Result<AbstractPlanNode::Ref>
    create(TableRef table, std::vector<access_method::Row> rows);

// INSERT ... SELECT
static storage::Result<AbstractPlanNode::Ref>
    create(TableRef table, AbstractPlanNode::Ref child);

const TableRef&                        table() const;
const std::vector<access_method::Row>& rows()  const;
bool                                   hasChild() const;
```

Rows come from a literal list or from a child, never both. The `INSERT ... SELECT`
overload checks the child's output schema against the target table's at plan
time, so a shape error surfaces before a single row has been written.

### UpdatePlanNode

```cpp
struct SetClause {
    std::size_t             column_index;
    AbstractExpression::Ref expression;
};

static storage::Result<AbstractPlanNode::Ref>
    create(TableRef table, AbstractPlanNode::Ref child, std::vector<SetClause> set_clauses);

const TableRef&               table()      const;
const std::vector<SetClause>& setClauses() const;
```

Partial updates are the point: the executor starts from the child's row and
overwrites only the listed columns, so an unmentioned column keeps its value
without the planner synthesizing an identity expression for it.

A `SET` expression's type is checked against its target column by
[value *category*](expressions.md#type-rules), not by exact type. Assigning an
`INT32` constant to a `DOUBLE` column is fine and gets widened at run time;
assigning a string to it is a plan-time `TypeMismatch`.

### DeletePlanNode

```cpp
static storage::Result<AbstractPlanNode::Ref>
    create(TableRef table, AbstractPlanNode::Ref child);

const TableRef& table() const;
```

Consumes `(RID, Row)` pairs and tombstones each RID. Only the RID is used, but
`create` still requires the child to produce whole rows of the target table —
because a projected tuple carries no RID, that is the only child shape that can
actually supply one.

## Output schema derivation

Each node owns its output `Schema`, computed by its `create()` factory:

- **SeqScan** copies the table's schema, rebuilt from `TableInfo::columns` by
  `resolveTable()`.
- **Filter** forwards its child's unchanged.
- **Project** *builds* one, from a `Column{alias, expr->returnType(),
  expr->returnLength()}` per expression. This is the only node whose schema does
  not already exist somewhere, and hence the only one whose `create()` can fail on
  schema grounds — a duplicate or oversized alias makes `Schema::create` return
  `SchemaInvalid`.
- **Insert/Update/Delete** all use `affectedRowsSchema()`: a single `INT64` column
  named `affected_rows`.

This is the module's answer to a small friction point: `Schema::create` is
fallible, but a constructor cannot fail. Pushing all schema construction into the
planner lets it use the codebase's standard `static Result<T> create(...)` pattern,
and leaves executors borrowing a `const Schema&` for free. It also means a caller
can inspect a query's result shape before running it.

## Binding names to indices

Plan nodes carry column *indices*, never names. Resolution happens exactly once,
when the plan is built, against `SystemCatalog::getTableInfo()` and
[`Schema::indexOf`](../access_method/schema.md#column-lookup-by-name).

This is not just tidiness. Every `SystemCatalog` lookup is a full sequential scan
of `dabbadb_tables` plus `dabbadb_columns`; resolving per row, or even per `init()`, would
make a trivial query quadratic in the number of registered tables. `plan_common.h`
exists to make the one-time resolution explicit:

```cpp
struct TableRef {
    storage::LogicalPageId table_id;
    std::string            table_name;
    std::string            file_name;
    access_method::Schema  schema;
};

storage::Result<TableRef> resolveTable(catalog::SystemCatalog& catalog,
                                       const std::string&      table_name);
bool schemasMatch(const access_method::Schema& lhs, const access_method::Schema& rhs);
storage::Result<access_method::Schema> affectedRowsSchema();
```

## Building executors from a plan

```cpp
storage::Result<AbstractExecutor::Ref> buildExecutor(ExecutionContext*       context,
                                                     const AbstractPlanNode* plan);
```

A free function, because it has no state — the same reasoning that makes
`access_method::heap_page` a namespace of free functions. It walks the plan tree
bottom-up, building each node's children before the node itself.

It returns `Result<std::unique_ptr<...>>` rather than the repo's usual
`Result<ConcreteType>`. A polymorphic type cannot travel by value through
`Result<T>` without slicing, and `unique_ptr` needs no "invalid sentinel" default
constructor because `Result<T>`'s value-initialization already yields `nullptr`.
This is the one place the fallible-construction convention is deliberately adapted
rather than followed literally.

## Error handling

| Error Code | Condition |
|---|---|
| `TableNotFound` | A scan, insert, update or delete names a table the catalog does not know. |
| `SchemaInvalid` | A projection's aliases are duplicated or oversized; or a catalog's stored columns no longer form a valid schema. |
| `PlanInvalid` | A null child, expression or predicate; an empty projection or `VALUES` list; an empty, duplicated or out-of-range `SET` clause list; a node with the wrong child count. |
| `TypeMismatch` | A filter predicate that is not `BOOLEAN`; a `SET` expression not in the same value category as its target column. |
| `InvalidRow` | An `INSERT ... SELECT`, `UPDATE` or `DELETE` whose child's output schema does not match the target table's — in practice, a projection where whole rows are required. |
| `ColumnNotFound` | A column reference names a column absent from the schema it was bound against. |

All fallible operations return a `storage::Result<T>`; nothing throws.

## Scope and future work

- No limit or distinct nodes (a `GroupByPlanNode` over every column is a distinct).
  The `children_` vector and the `PlanNodeType` tag are the two places shaped to
  absorb them.
- No `EXPLAIN` / plan printer. It is the obvious next forty lines.
- No plan serialization, and no cost or cardinality estimates.
- No index-scan node, because there are no indexes.
