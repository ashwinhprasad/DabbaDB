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
    CHAR, // fixed-width byte string, width given by Column::length
};
```

**All types are fixed-size.** Variable-length types (VARCHAR, BLOB) are future
work. `CHAR(N)` is fixed to exactly N bytes — strings shorter than N are
zero-padded on serialization and trimmed back on deserialization; strings longer
than N are rejected with `RecordTooLarge`.

### Column

```cpp
struct Column {
    std::string name;
    ColumnType  type;
    uint32_t    length = 0; // byte width for CHAR; must be 0 for every other type

    uint32_t sizeInBytes() const; // 4 for INT32, 8 for INT64/DOUBLE, 1 for BOOLEAN, length for CHAR
};
```

Column names are capped at 31 characters (`MAX_COLUMN_NAME_LENGTH`) because they
are persisted in a fixed-width slot on the table header page (see
[heap.md](heap.md#header-page-layout)).

## Schema

```cpp
class Schema {
public:
    static storage::Result<Schema> create(std::vector<Column> columns);

    const std::vector<Column>& columns() const;
    std::size_t                columnCount() const;
    uint32_t                   rowSize() const; // sum of all column sizes
    uint32_t                   offsetOf(std::size_t index) const;
};
```

`Schema::create` validates the column list and computes packed byte offsets for
each column. It rejects:

- An empty column list.
- Duplicate or oversized (> 31 chars) column names.
- A `CHAR` column with `length == 0`.
- A non-`CHAR` column with `length != 0`.

### Packed layout

Columns are laid out in order with no padding:

```
Row with schema [id: INT32, name: CHAR(16), score: DOUBLE, active: BOOLEAN]

┌────────────┬─────────────────────────────┬─────────────────┬──────────┐
│ id (4B)    │ name (16B)                   │ score (8B)       │ active(1B)│
└────────────┴─────────────────────────────┴─────────────────┴──────────┘
 offset 0     offset 4                       offset 20         offset 28

rowSize() = 29 bytes
```

`offsetOf(index)` returns the byte offset of column `index` within a serialized
row.

## Row

```cpp
using Value = std::variant<int32_t, int64_t, double, bool, std::string>;

class Row {
public:
    explicit Row(std::vector<Value> values);

    const std::vector<Value>& values() const;
    const Value&               get(std::size_t index) const;

    bool operator==(const Row& other) const;

    storage::Result<void> serialize(const Schema& schema, std::byte* dest) const;
    static storage::Result<Row> deserialize(const Schema& schema, const std::byte* src);
};
```

A `Row` holds one row's worth of typed values, in schema column order. Its
value count and types must match the schema it is serialized against, or
`serialize()` returns `InvalidRow`.

### Serialization

`serialize(schema, dest)` writes exactly `schema.rowSize()` bytes into `dest`,
one field after another at the offsets computed by the schema. For each column:

- **INT32, INT64, DOUBLE, BOOLEAN**: `memcpy` the value as-is (native-endian,
  matching `Page::write<T>`).
- **CHAR(N)**: copy up to N bytes from the string, then zero-pad the rest. If
  the string is longer than N, return `RecordTooLarge`.

**Example:**

```
Schema: [id: INT32, name: CHAR(16), score: DOUBLE]
Row:    {42, "alice", 3.5}

Serialized (29 bytes):
┌──────────┬────────────────────────────────────┬────────────────┐
│ 42 (4B)  │ "alice\0\0\0\0\0\0\0\0\0\0" (16B)  │ 3.5 (8B)       │
└──────────┴────────────────────────────────────┴────────────────┘
```

### Deserialization

`deserialize(schema, src)` reads `schema.rowSize()` bytes from `src`,
reconstructing one `Value` per column. For `CHAR(N)`, the string is trimmed at
the first `\0` byte or at N bytes, whichever comes first.

## Error handling

| Error Code | Condition |
|---|---|
| `SchemaInvalid` | Schema validation failed: empty column list, duplicate names, oversized names, `CHAR` with `length == 0`, or non-`CHAR` with nonzero length. |
| `InvalidRow` | Row's value count or types don't match the schema. |
| `RecordTooLarge` | A `CHAR` value is longer than its column's declared length. |

All fallible operations return a `storage::Result<T>`; nothing throws.
