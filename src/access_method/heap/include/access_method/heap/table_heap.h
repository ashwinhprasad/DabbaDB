// src/access_method/heap/include/access_method/heap/table_heap.h
#pragma once

#include "access_method/heap/rid.h"
#include "access_method/heap/table_iterator.h"
#include "access_method/schema/row.h"
#include "access_method/schema/schema.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "transaction/transaction.h"

namespace access_method {

// A heap-organized table: an unordered, singly-linked chain of fixed-size
// slotted data pages (see heap_page.h), preceded by one header page holding
// the schema and the chain's first/last page ids.
//
// A table's identity IS tableId() — the LogicalPageId of its header page.
// TableHeap itself has no notion of a table name; callers remember tableId()
// (and file_name) across a create()/open() pair, typically via
// catalog::SystemCatalog (see docs/catalog/system-catalog.md).
class TableHeap {
public:
    // An invalid sentinel, required so Result<TableHeap> can value-initialize.
    TableHeap() = default;

    // Allocates a header page and one initial data page, and writes the schema
    // durably into the header. Fails with SchemaInvalid if the schema has more
    // columns than fit on one page, or RecordTooLarge if one row wouldn't fit
    // in an otherwise-empty data page.
    //
    // file_name: name for the table's backing file (e.g., "table_users").
    // Should be a simple name without path or extension. The directory will
    // construct the full path. This ensures each table gets its own file.
    static storage::Result<TableHeap> create(storage::BufferPoolManager& bpm,
                                              Schema                       schema,
                                              const std::string&           file_name);

    // Reopens a table given the LogicalPageId of its header page. Fails with
    // TableCorrupted if the page's magic/version/record-size don't check out.
    //
    // file_name: the same name used when creating the table. Callers (tests, and
    // eventually a catalog) must remember both table_id and file_name.
    static storage::Result<TableHeap> open(storage::BufferPoolManager& bpm,
                                            storage::LogicalPageId       table_id,
                                            const std::string&           file_name);

    bool                    isValid() const { return bpm_ != nullptr; }
    storage::LogicalPageId tableId() const { return header_page_id_; }
    const Schema&           schema() const { return schema_; }

    // Serializes `row` against schema() and appends it, allocating a new data
    // page if the current last one is full.
    storage::Result<RID> insertRow(const Row& row, transaction::Transaction* txn = nullptr);

    // Fails with RecordNotFound if rid does not refer to a live row.
    storage::Result<Row> getRow(RID rid, transaction::Transaction* txn = nullptr);

    // Replaces the row at `rid` with `row`, and returns the RID it now lives at.
    //
    // If the new serialized form fits the existing slot -- always true for a
    // schema with no VARCHAR columns, since every row is then the same size --
    // the record is overwritten in place and the SAME rid comes back. Otherwise
    // the row is re-inserted elsewhere and a NEW rid comes back. Callers must not
    // assume RID stability across an update.
    //
    // IMPORTANT: the relocating path inserts the new version BEFORE tombstoning
    // the old one. Without a WAL the pair cannot be made atomic, and a transient
    // duplicate (which re-running the delete resolves) is strictly better than
    // the lost row a failed insert after a successful delete would leave. Peak
    // space for the row is doubled for the duration.
    //
    // Fails with RecordNotFound if rid does not refer to a live row, or with
    // InvalidRow / RecordTooLarge if `row` does not match schema().
    storage::Result<RID> updateRow(RID rid, const Row& row, transaction::Transaction* txn = nullptr);

    // Tombstones the slot; the space is reused by a future insertRow. Fails
    // with RecordNotFound if rid does not refer to a live row.
    storage::Result<void> deleteRow(RID rid, transaction::Transaction* txn = nullptr);

    // A cursor over every live row, in page-chain order.
    TableIterator begin(transaction::Transaction* txn = nullptr) const;

    static storage::Result<void> applyUndo(storage::BufferPoolManager& bpm,
                                           const transaction::UndoRecord& record);

private:
    TableHeap(storage::BufferPoolManager* bpm, storage::LogicalPageId header_page_id,
              Schema schema, storage::LogicalPageId first_page_id,
              storage::LogicalPageId last_page_id, std::string file_name);

    // Allocates a fresh data page, links it after the current last page, and
    // updates the header page and last_page_id_ to point at it.
    storage::Result<void> appendNewDataPage();
    storage::Result<void> lockRow(transaction::Transaction* txn, RID rid, bool write);
    storage::Result<void> recordBefore(transaction::Transaction* txn, const storage::Page& page,
                                       RID rid, bool inserted = false);

    storage::BufferPoolManager* bpm_             = nullptr;
    storage::LogicalPageId      header_page_id_  = storage::INVALID_LOGICAL_PAGE_ID;
    Schema                      schema_;
    storage::LogicalPageId      first_page_id_   = storage::INVALID_LOGICAL_PAGE_ID;
    storage::LogicalPageId      last_page_id_    = storage::INVALID_LOGICAL_PAGE_ID; // cached append target
    std::string                 file_name_;       // backing file name (without path/extension)
    // Shared by copies; the database heap cache supplies one heap per table.
    std::shared_ptr<std::mutex> append_mutex_ = std::make_shared<std::mutex>();
};

} // namespace access_method
