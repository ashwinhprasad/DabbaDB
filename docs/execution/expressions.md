# Expressions

Module: `execution` · Headers:
[abstract_expression.h](/src/execution/include/execution/expressions/abstract_expression.h),
[column_value_expression.h](/src/execution/include/execution/expressions/column_value_expression.h),
[constant_expression.h](/src/execution/include/execution/expressions/constant_expression.h),
[comparison_expression.h](/src/execution/include/execution/expressions/comparison_expression.h),
[logic_expression.h](/src/execution/include/execution/expressions/logic_expression.h),
[arithmetic_expression.h](/src/execution/include/execution/expressions/arithmetic_expression.h),
[value_compare.h](/src/execution/include/execution/value_compare.h)
· Depends on: `access_method_schema`, `storage_common`

An expression is a pure function `(Row, Schema) -> Result<Value>`. No I/O, no
buffer pool, no catalog — which is why the whole hierarchy is testable against a
hand-built `Schema` and `Row`, and why
[expression_test.cpp](/tests/execution/expression_test.cpp) needs no fixture at
all.

`Value` is reused verbatim from [`access_method::Row`](../access_method/schema.md)
rather than redefined, so a projected tuple is an ordinary `Row` that can be
handed straight back to `TableHeap::insertRow`.

## An expression tree

`balance > 100.0 AND name = 'alice'`:

```
                      ┌──────────────────────────┐
                      │  LogicExpression (AND)    │ -> BOOLEAN
                      └───────┬──────────┬───────┘
                     left     │          │     right
              ┌───────────────▼──┐   ┌───▼──────────────────┐
              │ Comparison (GT)   │   │ Comparison (EQ)       │
              └────┬─────────┬───┘   └────┬────────────┬────┘
                   │         │            │            │
        ┌──────────▼──┐ ┌────▼───────┐ ┌──▼─────────┐ ┌▼──────────────┐
        │ ColumnValue  │ │ Constant   │ │ ColumnValue│ │ Constant       │
        │  #2 DOUBLE   │ │  100.0     │ │  #1 VARCHAR│ │  "alice"       │
        └──────────────┘ └────────────┘ └────────────┘ └───────────────┘
```

## AbstractExpression

```cpp
class AbstractExpression {
public:
    using Ref = std::unique_ptr<AbstractExpression>;

    virtual ~AbstractExpression() = default;

    virtual storage::Result<access_method::Value>
        evaluate(const access_method::Row&    row,
                 const access_method::Schema& schema) const = 0;

    virtual access_method::ColumnType returnType() const = 0;
    virtual uint32_t                  returnLength() const { return 0; }
};
```

`evaluate` returns a `Result<Value>` rather than a bare `Value` because this
codebase does not use exceptions and evaluation genuinely can fail: a comparison
can be handed incompatible types, a column reference can be pointed at the wrong
child, integer division can divide by zero.

`returnType()` and `returnLength()` are what make static checking possible.
`ProjectPlanNode` uses them to build its output `Schema` without running the
query, and `FilterPlanNode` uses `returnType()` to reject a non-boolean predicate
when the plan is built rather than on the first row.

Every subclass has a `static create(...)` factory (`Result<Ref>`, except
`ConstantExpression::create`, which cannot fail) and a private constructor,
matching `Schema::create` and `TableHeap::create`.

## Public API

| Expression | Evaluates to | Notes |
|---|---|---|
| `ColumnValueExpression` | the row's value at `columnIndex()` | resolved from a name at plan time; evaluation is one vector index |
| `ConstantExpression` | its literal `Value` | ignores the row entirely |
| `ComparisonExpression` | `BOOLEAN` | `EQ`, `NE`, `LT`, `LE`, `GT`, `GE` |
| `LogicExpression` | `BOOLEAN` | `AND`, `OR`, `NOT`; short-circuits |
| `ArithmeticExpression` | the wider operand type | `ADD`, `SUB`, `MUL`, `DIV`; numeric only |

### ColumnValueExpression

```cpp
static storage::Result<AbstractExpression::Ref>
    create(const access_method::Schema& schema, const std::string& column_name);
static storage::Result<AbstractExpression::Ref>
    create(const access_method::Schema& schema, std::size_t column_index);

std::size_t        columnIndex() const;
const std::string& columnName()  const;
```

The name is resolved to an ordinal *once*, via
[`Schema::indexOf`](../access_method/schema.md#column-lookup-by-name), and the
column's `Column` descriptor is copied out. Nothing below the planner ever sees a
column name again. An unknown name fails with `ColumnNotFound`.

`evaluate` additionally checks that the row's value count matches the schema's
column count, and that the value it finds is in the same category as the column's
declared type. Both catch an expression wired to the wrong child, which would
otherwise read a neighbouring column's value and return a plausible wrong answer.

### ConstantExpression

```cpp
static AbstractExpression::Ref create(access_method::Value value);
const access_method::Value& value() const;
```

Its type follows the `Value` alternative it holds. String literals type as
`VARCHAR`, which compares and assigns identically to `CHAR`.

An empty string literal reports `returnLength() == 1` rather than 0, because
`Schema::create` rejects a `VARCHAR` column of length 0 and a projected empty
constant would otherwise produce an unbuildable output schema.

> `Value{"text"}` selects `std::string` only because the project builds as C++20.
> Before P0608R3 the variant's converting constructor preferred the `bool`
> alternative for a `const char*`. Do not lower the standard.

### ComparisonExpression

```cpp
enum class ComparisonType { EQ, NE, LT, LE, GT, GE };

static storage::Result<AbstractExpression::Ref>
    create(ComparisonType type, AbstractExpression::Ref left,
           AbstractExpression::Ref right);
```

Always returns `BOOLEAN`. Every ordering decision is delegated to
`compareValues()` — see [Type rules](#type-rules) below.

Operand types are *not* checked at plan time, because an `INT32` column against a
`DOUBLE` constant is perfectly legal. The only pairs that can fail are
cross-category ones, and those are caught per row.

| `ColumnType` | `EQ` `NE` | `LT` `LE` `GT` `GE` | Ordering |
|---|---|---|---|
| `INT32`, `INT64`, `DOUBLE` | yes | yes | numeric, with promotion |
| `BOOLEAN` | yes | yes | `false` < `true` |
| `CHAR(N)`, `VARCHAR(N)` | yes | yes | lexicographic, on the **trimmed** value |

The `CHAR` row is worth spelling out. `Row::deserialize` truncates a `CHAR` value
at its first `NUL` (see
[schema.md](../access_method/schema.md#deserialization)), so a `CHAR(8)` holding
`"ab"` arrives as exactly `"ab"`, never as eight bytes. Comparisons therefore
never see the padding — a predicate written against the padded form would
silently never match.

### LogicExpression

```cpp
enum class LogicType { AND, OR, NOT };

static storage::Result<AbstractExpression::Ref>
    create(LogicType type, AbstractExpression::Ref left, AbstractExpression::Ref right);
```

`AND` and `OR` take two children; `NOT` takes one and expects `nullptr` as
`right`. A child whose `returnType()` is not `BOOLEAN` is rejected at plan time
with `TypeMismatch`, so the error surfaces before the query runs rather than on
the first row.

There are no NULLs in this engine, so this is ordinary two-valued logic — no SQL
`UNKNOWN`, no three-valued truth table:

| `a` | `b` | `a AND b` | `a OR b` | `NOT a` |
|---|---|---|---|---|
| true | true | true | true | false |
| true | false | false | true | false |
| false | true | false | true | true |
| false | false | false | false | true |

**Short-circuiting is part of the contract, not an accident.** `AND` stops at the
first `false` operand and `OR` at the first `true` one. A consequence worth
stating plainly, because it looks like a bug otherwise: an error in the *skipped*
branch is not reported, so `false AND (id > 'text')` evaluates to `false` rather
than failing with `TypeMismatch`. That matches every real SQL engine. When the
branch *is* reached, its error propagates normally.

### ArithmeticExpression

```cpp
enum class ArithmeticType { ADD, SUB, MUL, DIV };

static storage::Result<AbstractExpression::Ref>
    create(ArithmeticType type, AbstractExpression::Ref left,
           AbstractExpression::Ref right);
```

Both operands must be numeric, checked at plan time. The result type is the wider
of the two: `DOUBLE` if either side is `DOUBLE`, else `INT64` if either side is
`INT64`, else `INT32`. Integer arithmetic wraps on overflow exactly as the
underlying C++ types do; there is no overflow detection.

Integer division by zero fails with `InvalidRow`. Floating-point division by zero
is left alone — it yields IEEE `inf`/`nan`, which is well-defined.

This is what makes `UPDATE` useful. Without it a `SET` clause could only assign
literals, and `SET balance = balance * 1.1` would be inexpressible.

## Type rules

Two values are comparable only if they fall in the same category:

```cpp
enum class ValueCategory { Numeric, Boolean, String };
```

`INT32`/`INT64`/`DOUBLE` are `Numeric`, `BOOLEAN` is `Boolean`, `CHAR`/`VARCHAR`
are `String`. Comparing across categories — an integer against a string, a bool
against an integer — fails with `TypeMismatch` and a message naming both types.
`active = 1` is an error, not silently true.

**Within** the numeric category, values are promoted rather than rejected:

- both operands integral → widened to `int64_t` and compared exactly
- either operand `DOUBLE` → both widened to `double`

Promotion is deliberate. There is no binder to insert casts, so a strict rule
would force every hand-built plan to spell out `int64_t{5}` against an `INT64`
column and `100.0` against a `DOUBLE` one — hostile, and a rich source of
predicates that quietly match nothing. The cost is the usual one: comparing an
integer beyond 2^53 against a double loses precision. Two *integral* operands
never take that path, so exact `INT64` comparison is preserved.

```cpp
// value_compare.h -- the single source of truth for how two Values relate.
storage::Result<int> compareValues(const access_method::Value& lhs,
                                   const access_method::Value& rhs);
```

> **Never use `operator<` or `operator==` on a `Value` directly.** `std::variant`
> orders by *alternative index* before it looks at the payload, so
> `Value{int64_t{1}} < Value{int32_t{2}}` is `false` — the `int64_t` alternative
> simply has a higher index. `compareValues` exists so that mistake cannot be made
> by accident, and
> [`ValueCompareTest.RawVariantOrderingWouldGetIntegerPromotionWrong`](/tests/execution/expression_test.cpp)
> guards against anyone reintroducing it.

Assignment uses the same categories through a companion helper:

```cpp
storage::Result<access_method::Value> coerceTo(const access_method::Value& value,
                                               access_method::ColumnType   target);
```

`coerceTo` converts a value into the exact `Value` alternative its target column
stores, widening or narrowing freely within `Numeric` and passing strings and
bools through untouched. It is what lets an `INSERT` supply `int32_t{5}` for a
`DOUBLE` column, and what `UpdateExecutor` applies to every `SET` result.

## Error handling

| Error Code | Condition |
|---|---|
| `ColumnNotFound` | A `ColumnValueExpression` names a column absent from the schema, or its index is past the last column. |
| `TypeMismatch` | Comparison or assignment across value categories; a `LogicExpression` operand that is not `BOOLEAN`; an `ArithmeticExpression` operand that is not numeric; a `ColumnValueExpression` whose declared type disagrees with the row. |
| `InvalidRow` | The row's value count does not match its schema's column count, or an integer division by zero. |
| `PlanInvalid` | A null operand, or the wrong operand count for the operator (`NOT` with two children, `AND` with one). |

All fallible operations return a `storage::Result<T>`; nothing throws.

## Scope and future work

- No `NULL` or three-valued logic. This is the single largest divergence from
  SQL, and it is a row-format constraint, not an expression one: `Value` has no
  `std::monostate` alternative and the serialized row has no null bitmap.
- No `LIKE`, `IN`, `BETWEEN`, or `IS NULL`.
- No function calls, no explicit `CAST`.
- No constant folding, and no common-subexpression elimination — an expression
  tree is walked in full for every row.
- No string concatenation; `ArithmeticExpression` is numeric-only.
