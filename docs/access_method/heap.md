# Heap Access Method

Module: `access_method_heap` · Headers:
[rid.h](/src/access_method/heap/include/access_method/heap/rid.h),
[heap_page.h](/src/access_method/heap/include/access_method/heap/heap_page.h),
[table_heap.h](/src/access_method/heap/include/access_method/heap/table_heap.h),
[table_iterator.h](/src/access_method/heap/include/access_method/heap/table_iterator.h)
· Depends on: `access_method_schema`, `storage_buffer_pool`

The heap access method stores rows in an unordered, singly-linked chain of
slotted data pages. Every record in a table is the same fixed size (determined
by its schema), so deleted slots can be reused verbatim without compaction.

## RID (Record Identifier)

```cpp
struct RID {
    storage::LogicalPageId page_id;
    uint16_t                slot_num;
};
```

One row's permanent address: the logical page it lives on, plus its slot number
within that page's slot directory. An RID remains stable even if the row is
deleted and the slot is later reused — the new row inserted into that slot gets
a different conceptual identity but the same physical RID.

## Slotted page layout

Each heap data page uses a **slotted** structure: a header at the front, a slot
directory growing forward, record data growing backward from the page end, and
free space in the middle. With variable-length columns (`VARCHAR`), different
records can have different sizes, all tracked by the slot directory.

```
┌───────────────────────────────────────────────────────────────────┐
│ Page Header (8 bytes)                                             │
│   next_page_id (u32) | slot_count (u16) | free_space_offset (u16) │
├───────────────────────────────────────────────────────────────────┤ offset 8
│ Slot Directory (grows forward, 4 bytes per slot)                  │
│   slot 0: offset (u16) | length (u16)                              │
│   slot 1: offset (u16) | length (u16)                              │
│   slot 2: offset (u16) | length (u16)                              │
│   ...                                                              │
├───────────────────────────────────────────────────────────────────┤
│                      (free space)                                  │
│                                                                    │
├───────────────────────────────────────────────────────────────────┤ offset = free_space_offset
│ Record Data (grows backward from end of page)                     │
│   record for slot 2                                                │
│   record for slot 1                                                │
│   record for slot 0                                                │
└───────────────────────────────────────────────────────────────────┘ offset PAGE_SIZE (4096)
```

### Header fields

| Field | Type | Meaning |
|---|---|---|
| `next_page_id` | `LogicalPageId` (u32) | Next page in the chain, or `INVALID_LOGICAL_PAGE_ID` if this is the last. |
| `slot_count` | `uint16_t` | Number of slot entries (both live and deleted). |
| `free_space_offset` | `uint16_t` | Byte offset where the record data area currently begins (starts at 4096, decreases as records are appended). |

### Slot directory

Each slot is 4 bytes:

| Field | Type | Meaning |
|---|---|---|
| `offset` | `uint16_t` | Byte offset of this slot's record within the page. |
| `length` | `uint16_t` | Byte length of the record. Bit 15 = tombstone flag; bits 0-14 = actual length. |

**Tombstones**: When a record is deleted, bit 15 of the `length` field is set
(the tombstone flag), while bits 0-14 preserve the original record length. This
allows the slot to be reused by a future insert if the new record fits in the
available space.

`length & 0x8000`: tombstone flag  
`length & 0x7FFF`: actual record length (for live records) or available space
(for tombstones)

For live records, the length field stores the actual serialized size (which may
be less than `schema.rowSize()` for schemas with `VARCHAR` columns).

### Insertion

`insertRecord(page, record, record_size)`:

1. **Reuse a tombstoned slot with sufficient space**: scan the slot directory for
   a slot with the tombstone flag set and enough space (`actualLength() >=
   record_size`). If found, `memcpy` the new record to the slot's preserved
   `offset`, set `length = record_size` (clearing the tombstone flag), and return
   that `slot_num`.
   
   This enables efficient slot reuse for variable-length records: a deleted 100-byte
   record's slot can be reused by any record ≤ 100 bytes.

2. **Otherwise, append a new slot**: if
   `freeSpaceBytes() >= SLOT_SIZE + record_size`, decrement `free_space_offset`
   by `record_size`, write the record there, append a new slot entry at
   `slot_count`, increment `slot_count`, and return the new `slot_num`.

3. **Otherwise, return `std::nullopt`** — the page is full.

**Note**: Small deleted slots may go unused if future records are too large to
fit. This causes internal fragmentation but avoids the complexity of compaction.
For schemas with many variable-length columns, this may waste space over time.

### Deletion

`deleteRecord(page, slot_num)`:

- Verifies `slot_num < slot_count` and the slot is not already deleted.
- Sets the tombstone flag (bit 15 of `length`) while preserving the original
  length in bits 0-14 (to track available space for future reuse).
- The record bytes are left in place (orphaned); they will be overwritten on the
  next reuse of this slot.

### Read

`readRecord(page, slot_num, dest, record_size)`:

- Verifies `slot_num < slot_count` and the slot is live (`length != 0`).
- `memcpy`s `record_size` bytes from the slot's `offset` into `dest`.

## Header page layout

Each table has exactly one **header page** (page 0 of the table) storing its
schema and metadata. Its `LogicalPageId` is the table's identity in lieu of a
catalog.

```
┌───────────────────────────────────────────────────────────────────┐
│ magic (u64, 0xDABBADB00A55E11A) | version (u32, 1)                │
├───────────────────────────────────────────────────────────────────┤
│ record_size (u32) | column_count (u16) | reserved (u16)            │
├───────────────────────────────────────────────────────────────────┤
│ first_page_id (u32) | last_page_id (u32) | page_count (u32)        │
├───────────────────────────────────────────────────────────────────┤ offset 32
│ Column Entry 0 (40 bytes)                                         │
│   name (char[32], null-padded) | type (u8) | length (u32) | res(3)│
├───────────────────────────────────────────────────────────────────┤
│ Column Entry 1 (40 bytes)                                         │
│   ...                                                              │
├───────────────────────────────────────────────────────────────────┤
│ ...                                                                │
│   (max ~101 column entries per page)                              │
└───────────────────────────────────────────────────────────────────┘
```

### Fields

| Offset | Field | Type | Meaning |
|---|---|---|---|
| 0 | `magic` | `uint64_t` | `0xDABBADB00A55E11A` — also an endianness guard (byte-swapped it is not equal to itself). |
| 8 | `version` | `uint32_t` | Format version (currently 1). |
| 12 | `record_size` | `uint32_t` | Byte size of one serialized row (`Schema::rowSize()`). |
| 16 | `column_count` | `uint16_t` | Number of columns. |
| 18 | `reserved` | `uint16_t` | Written as 0; reserved for future use. |
| 20 | `first_page_id` | `LogicalPageId` | First data page in the chain. |
| 24 | `last_page_id` | `LogicalPageId` | Last data page in the chain (cached for O(1) appends). |
| 28 | `page_count` | `uint32_t` | Total number of data pages (informational; not used for correctness). |
| 32 | columns | 40 bytes each | Column entries (see below). |

### Column entry (40 bytes)

| Field | Bytes | Type | Meaning |
|---|---|---|---|
| `name` | 32 | `char[32]` | Column name, null-padded. Max 31 characters + `\0`. |
| `type` | 1 | `uint8_t` | `ColumnType` enum value. |
| `length` | 4 | `uint32_t` | CHAR width, or 0 for other types. |
| reserved | 3 | — | Written as 0; reserved. |

With 32 bytes of fixed metadata and 40 bytes per column, a 4096-byte header page
fits **at most 101 columns**. `TableHeap::create` rejects schemas that don't
fit.

## TableHeap

```cpp
class TableHeap {
public:
    static storage::Result<TableHeap> create(storage::BufferPoolManager& bpm,
                                              Schema                      schema,
                                              const std::string&          file_name);
    static storage::Result<TableHeap> open(storage::BufferPoolManager& bpm,
                                            storage::LogicalPageId      table_id,
                                            const std::string&          file_name);

    bool                    isValid() const;
    storage::LogicalPageId tableId() const;
    const Schema&           schema() const;

    storage::Result<RID>  insertRow(const Row& row);
    storage::Result<Row>  getRow(RID rid);
    storage::Result<RID>  updateRow(RID rid, const Row& row);
    storage::Result<void> deleteRow(RID rid);

    TableIterator begin() const;
};
```

A `TableHeap` is a logical table: one header page followed by a singly-linked
chain of slotted data pages. It is the high-level interface callers use to
insert, retrieve, and delete rows.

### create()

1. Validates the schema fits on one header page (`column_count <= ~101`) and one
   row fits in a data page (`schema.rowSize() + 8 (header) + 4 (one slot) <=
   PAGE_SIZE`), returning `SchemaInvalid` or `RecordTooLarge` otherwise.
   
   For schemas with `VARCHAR` columns, `schema.rowSize()` is the maximum possible
   row size (all VARCHARs at max length). This ensures even the largest possible
   row fits in a page.

2. Allocates a header page via `bpm.newPage()`.
3. Allocates one initial data page, initializes it as an empty slotted page
   (`heap_page::initNewPage`).
4. Writes the schema, metadata, and page ids into the header page.
5. Returns a `TableHeap` whose `tableId()` is the header page's
   `LogicalPageId`.

**There is no name → table lookup built into `TableHeap` itself** — the caller
(tests, or [`catalog::SystemCatalog`](../catalog/system-catalog.md)) is
responsible for remembering `tableId()` and passing it to `open()` later.

### open()

1. `fetchRead` the header page.
2. Validates `magic` and `version` (returns `TableCorrupted` on mismatch).
3. Deserializes the schema from the column entries.
4. Verifies the stored `record_size` matches the reconstructed
   `schema.rowSize()` (returns `TableCorrupted` on mismatch).
5. Caches `first_page_id` and `last_page_id` for O(1) scans and appends.

### insertRow()

1. `row.serialize(schema, buffer)` — fails early with `InvalidRow` /
   `RecordTooLarge` if the row is malformed.
2. `fetchWrite(last_page_id_)` and attempt `heap_page::insertRecord`.
3. **If the page is full**, call `appendNewDataPage()` (allocates a fresh page,
   links it into the chain, updates the header), then retry. A freshly allocated
   page is guaranteed to have room given the create-time size check, so the
   second attempt always succeeds.
4. Returns the new row's `RID{page_id, slot_num}`.

### getRow() / deleteRow()

- `fetchRead` / `fetchWrite` the page from the `RID`.
- Call `heap_page::readRecord` / `heap_page::deleteRecord`.
- Return `RecordNotFound` if the slot is out of range or tombstoned.

### updateRow()

Serializes the new row first, then decides which of two paths to take.

**In place**, when the new record fits the existing slot
(`new_size <= slot.actualLength()`):

- `heap_page::updateRecord` overwrites the bytes at the slot's existing offset and
  rewrites the slot's length field.
- The **RID does not change**.
- For a schema with no `VARCHAR` column this is always the path taken, because
  every row serializes to exactly `schema.rowSize()` bytes.
- Shrinking forfeits the difference permanently. A live slot has no slack —
  records grow backward from the end of the page and the byte after a record
  belongs to its neighbour — so the slot's capacity is exactly its current length,
  and reclaiming the tail would need page compaction. This is the same trade-off
  the tombstone-preserves-length scheme already makes (see
  [Deletion](#slot-directory)).

**Relocating**, when it does not fit — the `VARCHAR`-grows case:

- The new version is inserted elsewhere via `insertRow`, then the old slot is
  tombstoned via `deleteRow`.
- The **RID changes**, and the new one is returned. Callers must not assume RID
  stability across an update. This is precisely what makes the
  [Halloween problem](../execution/executors.md#the-halloween-problem) reachable
  one layer up.
- The insert happens **before** the delete. Without a WAL the pair cannot be made
  atomic, and a transient duplicate — which re-running the delete resolves — is
  strictly better than the lost row a failed insert after a successful delete
  would leave. Peak space for the row is doubled for the duration.

> **Reentrancy.** The relocating path must release its write guard on
> `rid.page_id` before calling `insertRow`, which takes its own
> `fetchWrite(last_page_id_)`. For a recently appended row those are the same
> page, and holding both would self-deadlock on the frame's latch. This is the
> only place in the engine where that hazard is live;
> `TableHeapTest.UpdateRowOnTheLastPageDoesNotDeadlock` guards it.

### appendNewDataPage()

1. `bpm.newPage()` — allocates a fresh logical page.
2. Initialize it as an empty slotted page.
3. `fetchWrite(last_page_id_)` and set its `next_page_id` to the new page.
4. `fetchWrite(header_page_id_)`, update `last_page_id` and `page_count`.
5. Update the in-memory `last_page_id_` cache.

## TableIterator

```cpp
class TableIterator {
public:
    bool isValid() const;
    void next();
    RID  rid() const;
    storage::Result<Row> row() const;
};
```

A forward-only cursor over every **live** row in the table, in page-chain order.
Tombstoned slots are skipped transparently.

### Construction

`TableHeap::begin()` returns a `TableIterator` positioned at `first_page_id_`,
slot 0. The constructor immediately calls `advanceToNextLive()` to skip over any
leading tombstones and land on the first live row (or become invalid if the
table is empty).

### Iteration

```cpp
for (auto it = heap.begin(); it.isValid(); it.next()) {
    auto row_result = it.row();
    if (row_result.isErr()) { /* handle */ }
    const Row& r = row_result.value();
    // filter / process r
}
```

`next()` increments `current_slot_` and calls `advanceToNextLive()`, which:

1. Scans forward within the current page, skipping tombstoned slots.
2. If no live slot is found, follows `heap_page::nextPageId()` to the next page
   in the chain and resets `current_slot_ = 0`.
3. Repeats until a live slot is found, or the chain ends (becomes invalid).

`row()` lazily `fetchRead`s the current page, `heap_page::readRecord`s the slot,
and `Row::deserialize`s it. Filtering is the **caller's responsibility** — the
iterator itself has no predicate concept. Apply filters in the loop body and
`continue` / `break` as needed. The canonical caller is now
[`execution::FilterExecutor`](../execution/executors.md#filterexecutor).

**LIFETIME:** a `TableIterator` holds a raw `const Schema*` pointing into the
`TableHeap` that produced it. The heap must outlive every iterator taken from it.

## Error handling

| Error Code | Condition |
|---|---|
| `SchemaInvalid` | Schema doesn't fit on one header page, or was malformed (see [schema.md](schema.md)). |
| `RecordTooLarge` | Row size + overhead doesn't fit in one data page, or a CHAR/VARCHAR value exceeds its declared length. |
| `RecordNotFound` | An RID's slot is out of range or tombstoned — including an `updateRow` or `deleteRow` against a row that has already gone. |
| `TableCorrupted` | Header page's `magic` / `version` / `record_size` doesn't match expectations. |
| `InvalidRow` | Row's value count/types don't match the schema (see [schema.md](schema.md)). |

All fallible operations return a `storage::Result<T>`; nothing throws.
