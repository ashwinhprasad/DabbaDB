# Schema & Row

Module: `access_method_schema` · Headers:
[column.h](/src/access_method/schema/include/access_method/schema/column.h),
[schema.h](/src/access_method/schema/include/access_method/schema/schema.h),
[row.h](/src/access_method/schema/include/access_method/schema/row.h) · Depends
on: `storage_common` (only `Result<T>` / `Error`)

The schema module defines the column types, table schemas, and row DTOs used by
all access methods. Rows are serialized into and deserialized from byte buffers
according to a schema's packed layout.

## Column types

```cpp
enum class ColumnType : uint8_t {
    INT32,
    INT64,
    DOUBLE,
    BOOLEAN,
    CHAR,    // fixed-width byte string, width given by Column::length
    VARCHAR, // variable-length string, max length given by Column::length
};
```

**Fixed-size types**: INT32, INT64, DOUBLE, BOOLEAN have implicit fixed sizes (4,
8, 8, and 1 bytes respectively).

**Fixed-width strings**: `CHAR(N)` is fixed to exactly N bytes — strings shorter
than N are zero-padded on serialization and trimmed back on deserialization;
strings longer than N are rejected with `RecordTooLarge`.

**Variable-length strings**: `VARCHAR(N)` stores strings up to N bytes long. The
actual serialized size is 2 bytes (length prefix) + the string's actual length.
Strings longer than N are rejected with `RecordTooLarge`. Empty strings are
allowed and consume 2 bytes (just the length prefix).

### Column

```cpp
struct Column {
    std::string name;
    ColumnType  type;
    uint32_t    length = 0; // byte width for CHAR/VARCHAR; must be 0 for every other type

    bool isVariableLength() const; // true for VARCHAR
    uint32_t sizeInBytes() const;  // max size: actual for fixed types, max+2 for VARCHAR
};
```

Column names are capped at 31 characters (`MAX_COLUMN_NAME_LENGTH`) because they
are persisted in a fixed-width slot on the table header page (see
[heap.md](heap.md#header-page-layout)).

**For CHAR**: `length` specifies the exact byte width (zero-padded if shorter).

**For VARCHAR**: `length` specifies the maximum allowed string length. The actual
serialized size is `length + 2` bytes (2-byte length prefix + up to `length`
bytes of data).

**For other types**: `length` must be 0; the size is implicit.

## Schema

```cpp
class Schema {
public:
    static storage::Result<Schema> create(std::vector<Column> columns);

    const std::vector<Column>& columns() const;
    std::size_t                columnCount() const;
    uint32_t                   rowSize() const; // max byte size of a serialized row
    bool                       hasVariableLengthColumns() const;
    uint32_t                   offsetOf(std::size_t index) const;
    std::optional<std::size_t> indexOf(const std::string& name) const;
};
```

`Schema::create` validates the column list and computes packed byte offsets for
each column. It rejects:

- An empty column list.
- Duplicate or oversized (> 31 chars) column names.
- A `CHAR` or `VARCHAR` column with `length == 0`.
- A non-`CHAR`/`VARCHAR` column with `length != 0`.

`rowSize()` returns the maximum byte size of a serialized row. For schemas with
only fixed-size columns, this is the exact size. For schemas with `VARCHAR`
columns, this is the upper bound (actual rows may be smaller).

`hasVariableLengthColumns()` returns true if the schema contains any `VARCHAR`
columns.

### Column lookup by name

`indexOf(name)` returns the column's ordinal position, or `std::nullopt` if the
schema has no such column. It is a linear scan over `columns()` — a schema holds
at most ~101 columns (the header-page bound documented in
[heap.md](heap.md#header-page-layout)), so a hash map would buy nothing while
making every `Schema` copy more expensive, and `Schema` is copied into every
`TableHeap` and every plan node.

It returns `std::optional` rather than `Result` so that `Schema` stays free of
execution-layer error codes; callers turn `nullopt` into
`Error::columnNotFound(...)` with their own context.

The architecturally important half is *when* it gets called: **name resolution
happens once, when a query plan is built.** Executors and expressions only ever
see indices. See
[plan-nodes.md](../execution/plan-nodes.md#binding-names-to-indices).

### Packed layout

Columns are laid out in order with no padding. For fixed-size schemas, the layout
is straightforward:

```
Row with schema [id: INT32, name: CHAR(16), score: DOUBLE, active: BOOLEAN]

┌────────────┬─────────────────────────────┬─────────────────┬──────────┐
│ id (4B)    │ name (16B)                   │ score (8B)       │ active(1B)│
└────────────┴─────────────────────────────┴─────────────────┴──────────┘
 offset 0     offset 4                       offset 20         offset 28

rowSize() = 29 bytes (exact)
```

For schemas with `VARCHAR` columns, the offsets are computed assuming maximum
lengths, but actual rows may be shorter:

```
Row with schema [id: INT32, name: VARCHAR(20), email: VARCHAR(50)]

┌────────────┬───────────────────┬───────────────────────────────────┐
│ id (4B)    │ name (≤22B)        │ email (≤52B)                       │
└────────────┴───────────────────┴───────────────────────────────────┘
 offset 0     offset 4            offset 26

rowSize() = 78 bytes (maximum)

Actual row {42, "Alice", "alice@example.com"} serializes to:
┌────────────┬────┬───────────┬────┬──────────────────────┐
│ 42 (4B)    │ 5  │ "Alice"   │ 17 │ "alice@example.com"  │
└────────────┴────┴───────────┴────┴──────────────────────┘
             2B    5B          2B    17B

Actual size = 4 + 2 + 5 + 2 + 17 = 30 bytes
```

`offsetOf(index)` returns the maximum byte offset of column `index`. For
variable-length schemas, actual offsets during deserialization are computed
dynamically based on the length prefixes of preceding `VARCHAR` columns.

## Row

```cpp
using Value = std::variant<int32_t, int64_t, double, bool, std::string>;

class Row {
public:
    explicit Row(std::vector<Value> values);

    const std::vector<Value>& values() const;
    const Value&               get(std::size_t index) const;

    bool operator==(const Row& other) const;

    storage::Result<uint32_t> serialize(const Schema& schema, std::byte* dest) const;
    static storage::Result<Row> deserialize(const Schema& schema, const std::byte* src);
};
```

A `Row` holds one row's worth of typed values, in schema column order. Its
value count and types must match the schema it is serialized against, or
`serialize()` returns `InvalidRow`.

### Serialization

`serialize(schema, dest)` writes the row's values into `dest` and returns the
actual number of bytes written. For schemas with only fixed-size columns, this
equals `schema.rowSize()`. For schemas with `VARCHAR` columns, it may be less.

For each column:

- **INT32, INT64, DOUBLE, BOOLEAN**: `memcpy` the value as-is (native-endian).
- **CHAR(N)**: copy up to N bytes from the string, then zero-pad the rest. If
  the string is longer than N, return `RecordTooLarge`.
- **VARCHAR(N)**: write a 2-byte `uint16_t` length prefix, then copy the string
  data (no padding). If the string is longer than N, return `RecordTooLarge`.

**Example (VARCHAR):**

```
Schema: [id: INT32, name: VARCHAR(20), age: INT32]
Row:    {42, "Alice", 25}

Serialized (13 bytes):
┌──────────┬──────┬─────────────┬──────────┐
│ 42 (4B)  │ 5    │ "Alice"     │ 25 (4B)  │
└──────────┴──────┴─────────────┴──────────┘
            (2B)   (5B)

Returns 13 (actual bytes written)
```

### Deserialization

`deserialize(schema, src)` reads bytes from `src` and reconstructs a `Row`. For
fixed-size schemas, it reads exactly `schema.rowSize()` bytes. For variable-length
schemas, it reads dynamically based on the length prefixes:

- **INT32, INT64, DOUBLE, BOOLEAN**: `memcpy` from the current offset.
- **CHAR(N)**: read N bytes, trim at the first `\0` or at N bytes.
- **VARCHAR(N)**: read 2-byte length prefix, then read that many bytes as the
  string value.

Offsets are computed on-the-fly during deserialization for variable-length schemas,
as each `VARCHAR` field's actual length affects the offset of subsequent fields.

## Error handling

| Error Code | Condition |
|---|---|
| `SchemaInvalid` | Schema validation failed: empty column list, duplicate names, oversized names, `CHAR`/`VARCHAR` with `length == 0`, or non-`CHAR`/`VARCHAR` with nonzero length. |
| `InvalidRow` | Row's value count or types don't match the schema. |
| `RecordTooLarge` | A `CHAR` or `VARCHAR` value is longer than its column's declared (max) length. |
| `ColumnNotFound` | Raised by *callers* of `indexOf()` when it returns `nullopt`; `Schema` itself never manufactures it. |

All fallible operations return a `storage::Result<T>`; nothing throws.
