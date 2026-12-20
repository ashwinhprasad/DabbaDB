// src/access_method/heap/include/access_method/heap/table_heap.h
#pragma once

#include "access_method/heap/rid.h"
#include "access_method/heap/table_iterator.h"
#include "access_method/schema/row.h"
#include "access_method/schema/schema.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "transaction/transaction.h"

#include <functional>
#include <vector>

namespace access_method {

// What a predicate-aware page scan is asked to do (see TableHeap::scanPage).
struct ScanSpec {
    // Empty means "every row matches". An evaluation error aborts the scan with that error; it
    // is never read as "no match".
    std::function<storage::Result<bool>(const Row&)> predicate;

    // True if `predicate` is cheap, pure and cannot block (no IO, subquery or user code), so
    // it may run while the page latch is held. If false, scanPage copies each candidate row
    // out, releases the latch, evaluates, and then locks and re-checks.
    bool cheap_predicate = true;

    // Commit-duration lock taken on every row that is returned: S for a read, X when the rows
    // are about to be written (UPDATE/DELETE), so there is never an S -> X upgrade.
    transaction::LockMode lock_mode = transaction::LockMode::S;
};

struct ScannedRow {
    uint16_t slot = 0;
    RID      rid;
    Row      row;
};

struct ScanPageResult {
    std::vector<ScannedRow> rows; // in slot order
    storage::LogicalPageId  next_page_id = storage::INVALID_LOGICAL_PAGE_ID;
};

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

    // ── Predicate-aware sequential scan ───────────────────────────────────────
    //
    // Call beginScan() once, then scanPage() on the returned page id and on each
    // ScanPageResult::next_page_id until it is INVALID_LOGICAL_PAGE_ID.
    //
    // beginScan() takes the table lock (IS, or IX when spec.lock_mode is X) -- blocking, no
    // latch held -- and returns the first data page. With no transaction it takes nothing.
    storage::Result<storage::LogicalPageId> beginScan(transaction::Transaction* txn,
                                                      transaction::LockMode     mode) const;

    // Returns the rows of one page that satisfy spec.predicate. Under a transaction each
    // returned row is locked (spec.lock_mode) until the transaction ends; rows that do not
    // match are not locked long term. Without a transaction nothing is locked.
    //
    // THE PROBLEM. Evaluating a predicate is a read. Peeking at a row another transaction has
    // written but not committed can expose a dirty value: if T2 turns matching row R into a
    // non-matching one and has not committed, skipping R would lose a committed row should T2
    // abort (and the mirror image for a non-matching row turned matching). So the scan never
    // acts on a value written by another uncommitted transaction.
    //
    // THE ALGORITHM, per page.
    //   1. Latch the page (shared). Then, still under the latch, ask the lock manager once
    //      which slots of this page another transaction holds X on. Writers take the row X lock
    //      BEFORE latching the page exclusively, so a slot with a foreign X lock may hold an
    //      uncommitted value, and a slot without one holds a committed value (or our own) that
    //      cannot change while we keep the latch. Tombstones count too: a tombstone with a
    //      foreign X lock is an uncommitted DELETE that may yet roll back.
    //   2. For each slot: foreign X -> remember it in must_wait, do not look at it. Tombstone ->
    //      skip. Predicate false -> skip, no lock. Predicate true -> tryAcquire the row lock:
    //      success -> copy the row out; failure (a reader/writer holds it, or a writer is
    //      queued ahead) -> must_wait. Only non-blocking lock calls happen under the latch.
    //   3. Unlatch. For each must_wait slot, in RID order (a stable order reduces deadlocks):
    //      blocking lock with NO latch held, re-latch, RE-READ the slot (it may have been
    //      updated, deleted, or vacated and reused) and RE-EVALUATE the predicate. Still live
    //      and matching: keep the lock and emit. Otherwise the row is not part of the result
    //      and its lock is released early -- but only if this scan is what took it. A lock the
    //      transaction already held (from an earlier statement) is never given up, and a
    //      lock that was upgraded S -> X is kept, as strict 2PL requires.
    //   If the predicate is not cheap (spec.cheap_predicate == false) it is never run under the
    //   latch: candidate rows are copied out, the latch is released, the predicate is run, and
    //   every match is then locked and re-checked as in step 3, because the row may have
    //   changed once the latch went away.
    //
    // ISOLATION. Locks on returned rows are held to commit/abort (strict 2PL), so those rows
    // are repeatable. Rows that do not match are NOT locked, so another transaction may later
    // update one into matching; re-running the same scan in the same transaction can then
    // return additional rows. ANSI REPEATABLE READ permits such phantoms and this is a
    // deliberate trade for less lock-manager work and less blocking. Inserts were never
    // blocked by row locks, so insert phantoms already existed. Because every page and tuple
    // is still read, this does NOT reduce IO.
    storage::Result<ScanPageResult> scanPage(storage::LogicalPageId page_id,
                                             transaction::Transaction* txn,
                                             const ScanSpec&            spec) const;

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
    // The live row at `slot`, or nullopt if the slot is out of range or tombstoned.
    storage::Result<std::optional<Row>> readSlot(const storage::Page& page, uint16_t slot) const;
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
