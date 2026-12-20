// src/access_method/heap/src/table_heap.cpp
#include "access_method/heap/table_heap.h"

#include "access_method/heap/heap_page.h"

#include <algorithm>
#include <cstring>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace access_method {

using storage::Error;
using storage::LogicalPageId;
using storage::Page;
using storage::Result;

namespace {

// ─── Header page byte layout ──────────────────────────────────────────────────
//
// offset 0:  magic (u64)              offset 8:  version (u32)
// offset 12: record_size (u32)        offset 16: column_count (u16)
// offset 18: reserved (u16)           offset 20: first_page_id (u32)
// offset 24: last_page_id (u32)       offset 28: page_count (u32)
// offset 32: column entries, COLUMN_ENTRY_SIZE bytes each:
//   name (char[NAME_FIELD_SIZE], null-padded) | type (u8) | length (u32) | 3 reserved
inline constexpr uint64_t HEADER_MAGIC   = 0xDABBADB00A55E11AULL;
inline constexpr uint32_t HEADER_VERSION = 1;

inline constexpr std::size_t MAGIC_OFFSET         = 0;
inline constexpr std::size_t VERSION_OFFSET       = 8;
inline constexpr std::size_t RECORD_SIZE_OFFSET   = 12;
inline constexpr std::size_t COLUMN_COUNT_OFFSET  = 16;
inline constexpr std::size_t RESERVED_OFFSET      = 18;
inline constexpr std::size_t FIRST_PAGE_ID_OFFSET = 20;
inline constexpr std::size_t LAST_PAGE_ID_OFFSET  = 24;
inline constexpr std::size_t PAGE_COUNT_OFFSET    = 28;
inline constexpr std::size_t COLUMNS_START_OFFSET = 32;

inline constexpr std::size_t NAME_FIELD_SIZE  = 32; // fits MAX_COLUMN_NAME_LENGTH + 1
inline constexpr std::size_t COLUMN_ENTRY_SIZE = 40;

static_assert(NAME_FIELD_SIZE > MAX_COLUMN_NAME_LENGTH,
              "the name field must have room for a trailing null byte");

std::size_t maxColumnsPerPage() {
    return (storage::PAGE_SIZE - COLUMNS_START_OFFSET) / COLUMN_ENTRY_SIZE;
}

void writeHeader(Page& page, const Schema& schema, LogicalPageId first_page_id,
                  LogicalPageId last_page_id, uint32_t page_count) {
    page.write<uint64_t>(MAGIC_OFFSET, HEADER_MAGIC);
    page.write<uint32_t>(VERSION_OFFSET, HEADER_VERSION);
    page.write<uint32_t>(RECORD_SIZE_OFFSET, schema.rowSize());
    page.write<uint16_t>(COLUMN_COUNT_OFFSET, static_cast<uint16_t>(schema.columnCount()));
    page.write<uint16_t>(RESERVED_OFFSET, 0);
    page.write<LogicalPageId>(FIRST_PAGE_ID_OFFSET, first_page_id);
    page.write<LogicalPageId>(LAST_PAGE_ID_OFFSET, last_page_id);
    page.write<uint32_t>(PAGE_COUNT_OFFSET, page_count);

    const auto& columns = schema.columns();
    for (std::size_t i = 0; i < columns.size(); ++i) {
        const Column&     column       = columns[i];
        const std::size_t entry_offset = COLUMNS_START_OFFSET + i * COLUMN_ENTRY_SIZE;

        char name_buf[NAME_FIELD_SIZE] = {};
        std::memcpy(name_buf, column.name.data(), column.name.size());
        std::memcpy(page.raw() + entry_offset, name_buf, NAME_FIELD_SIZE);
        page.write<uint8_t>(entry_offset + NAME_FIELD_SIZE, static_cast<uint8_t>(column.type));
        page.write<uint32_t>(entry_offset + NAME_FIELD_SIZE + 1, column.length);
    }
}

Result<Schema> readSchema(const Page& page) {
    const uint16_t      column_count = page.read<uint16_t>(COLUMN_COUNT_OFFSET);
    std::vector<Column> columns;
    columns.reserve(column_count);

    for (uint16_t i = 0; i < column_count; ++i) {
        const std::size_t entry_offset = COLUMNS_START_OFFSET + i * COLUMN_ENTRY_SIZE;

        char name_buf[NAME_FIELD_SIZE + 1] = {}; // +1 guarantees a null terminator
        std::memcpy(name_buf, page.raw() + entry_offset, NAME_FIELD_SIZE);

        Column column;
        column.name   = std::string(name_buf);
        column.type   = static_cast<ColumnType>(page.read<uint8_t>(entry_offset + NAME_FIELD_SIZE));
        column.length = page.read<uint32_t>(entry_offset + NAME_FIELD_SIZE + 1);
        columns.push_back(std::move(column));
    }

    return Schema::create(std::move(columns));
}

} // namespace

TableHeap::TableHeap(storage::BufferPoolManager* bpm, LogicalPageId header_page_id,
                      Schema schema, LogicalPageId first_page_id, LogicalPageId last_page_id,
                      std::string file_name)
    : bpm_(bpm), header_page_id_(header_page_id), schema_(std::move(schema)),
      first_page_id_(first_page_id), last_page_id_(last_page_id),
      file_name_(std::move(file_name)) {}

Result<TableHeap> TableHeap::create(storage::BufferPoolManager& bpm, Schema schema,
                                     const std::string& file_name) {
    if (schema.columnCount() > maxColumnsPerPage()) {
        return Result<TableHeap>::err(
            Error::schemaInvalid("Schema has too many columns to fit on one header page"));
    }
    const uint32_t record_size = schema.rowSize();
    if (record_size + heap_page::HEADER_SIZE + heap_page::SLOT_SIZE > storage::PAGE_SIZE) {
        return Result<TableHeap>::err(Error::recordTooLarge(
            "Row size " + std::to_string(record_size) + " does not fit in one page"));
    }

    auto header_result = bpm.newPage(file_name);
    if (header_result.isErr()) {
        return Result<TableHeap>::err(header_result.error());
    }
    auto                  header_guard   = header_result.take();
    const LogicalPageId   header_page_id = header_guard.pageId();

    auto data_result = bpm.newPage(file_name);
    if (data_result.isErr()) {
        return Result<TableHeap>::err(data_result.error());
    }
    auto                data_guard    = data_result.take();
    const LogicalPageId data_page_id  = data_guard.pageId();
    heap_page::initNewPage(data_guard.mutablePage());
    data_guard.drop();

    writeHeader(header_guard.mutablePage(), schema, data_page_id, data_page_id, /*page_count=*/1);
    header_guard.drop();

    return Result<TableHeap>::ok(
        TableHeap(&bpm, header_page_id, std::move(schema), data_page_id, data_page_id, file_name));
}

Result<TableHeap> TableHeap::open(storage::BufferPoolManager& bpm, LogicalPageId table_id,
                                   const std::string& file_name) {
    auto header_result = bpm.fetchRead(table_id);
    if (header_result.isErr()) {
        return Result<TableHeap>::err(header_result.error());
    }
    auto        header_guard = header_result.take();
    const Page& page         = header_guard.page();

    if (page.read<uint64_t>(MAGIC_OFFSET) != HEADER_MAGIC
        || page.read<uint32_t>(VERSION_OFFSET) != HEADER_VERSION) {
        return Result<TableHeap>::err(
            Error::tableCorrupted("Table header page has an invalid magic/version"));
    }

    auto schema_result = readSchema(page);
    if (schema_result.isErr()) {
        return Result<TableHeap>::err(schema_result.error());
    }
    Schema schema = schema_result.take();

    if (page.read<uint32_t>(RECORD_SIZE_OFFSET) != schema.rowSize()) {
        return Result<TableHeap>::err(
            Error::tableCorrupted("Table header's stored record size doesn't match its schema"));
    }

    const LogicalPageId first_page_id = page.read<LogicalPageId>(FIRST_PAGE_ID_OFFSET);
    const LogicalPageId last_page_id  = page.read<LogicalPageId>(LAST_PAGE_ID_OFFSET);

    return Result<TableHeap>::ok(
        TableHeap(&bpm, table_id, std::move(schema), first_page_id, last_page_id, file_name));
}

Result<RID> TableHeap::insertRow(const Row& row, transaction::Transaction* txn) {
    if (txn) {
        auto locked = txn->lock(transaction::Resource::tableLock(header_page_id_), transaction::LockMode::IX);
        if (locked.isErr()) return Result<RID>::err(locked.error());
    }
    std::vector<std::byte> buffer(schema_.rowSize());
    auto serialize_result = row.serialize(schema_, buffer.data());
    if (serialize_result.isErr()) {
        return Result<RID>::err(serialize_result.error());
    }
    const uint16_t record_size = static_cast<uint16_t>(serialize_result.take());
    constexpr size_t kMaxPageAppendAttempts = 1000;
    size_t append_attempts = 0;
    std::lock_guard append_lock(*append_mutex_);

    for (;;) {
        auto guard_result = bpm_->fetchWrite(last_page_id_);
        if (guard_result.isErr()) {
            return Result<RID>::err(guard_result.error());
        }
        auto guard = guard_result.take();

        std::optional<Error> undo_error;
        auto reserve = [&](uint16_t slot) {
            if (undo_error) return false;
            if (!txn) return true;
            // Nonblocking reservation under the page latch: never publish a row
            // without X, and never reuse a slot still protected by another txn.
            if (!txn->locks.tryAcquire(txn->id,
                    transaction::Resource::row(header_page_id_, last_page_id_, slot), transaction::LockMode::X))
                return false;
            auto saved = recordBefore(txn, guard.page(), RID{last_page_id_, slot},
                                      slot == heap_page::slotCount(guard.page()));
            if (saved.isErr()) { undo_error = saved.error(); return false; }
            return true;
        };
        auto slot = heap_page::insertRecord(guard.mutablePage(), buffer.data(), record_size, reserve);
        if (undo_error) return Result<RID>::err(*undo_error);
        if (slot.has_value()) {
            return Result<RID>::ok(RID{last_page_id_, *slot});
        }

        // Page is full. Release before appending, since appendNewDataPage()
        // needs its own write latch on this same page to link the next one.
        guard.drop();

        if (++append_attempts >= kMaxPageAppendAttempts) {
            return Result<RID>::err(
                Error::internal("failed to insert row after too many page appends")
            );
        }

        auto append_result = appendNewDataPage();
        if (append_result.isErr()) {
            return Result<RID>::err(append_result.error());
        }
        // Retry against the freshly appended (empty) last page.
    }
}

Result<Row> TableHeap::getRow(RID rid, transaction::Transaction* txn) {
    auto locked = lockRow(txn, rid, false);
    if (locked.isErr()) return Result<Row>::err(locked.error());
    // RIDs should only reference data pages, not the header page.
    if (rid.page_id == header_page_id_) {
        return Result<Row>::err(Error::recordNotFound("RID does not refer to a live row"));
    }

    auto guard_result = bpm_->fetchRead(rid.page_id);
    if (guard_result.isErr()) {
        return Result<Row>::err(guard_result.error());
    }
    auto guard = guard_result.take();

    // For variable-length records, we need to read the actual stored length
    // from the slot entry, not the schema's max row size.
    if (rid.slot_num >= heap_page::slotCount(guard.page())) {
        return Result<Row>::err(Error::recordNotFound("RID does not refer to a live row"));
    }
    heap_page::SlotEntry slot = heap_page::slotAt(guard.page(), rid.slot_num);
    if (slot.isDeleted()) {
        return Result<Row>::err(Error::recordNotFound("RID does not refer to a live row"));
    }

    const uint16_t actual_length = slot.actualLength();
    std::vector<std::byte> buffer(actual_length);
    if (!heap_page::readRecord(guard.page(), rid.slot_num, buffer.data(), actual_length)) {
        return Result<Row>::err(Error::recordNotFound("RID does not refer to a live row"));
    }
    return Row::deserialize(schema_, buffer.data());
}

Result<RID> TableHeap::updateRow(RID rid, const Row& row, transaction::Transaction* txn) {
    auto locked = lockRow(txn, rid, true);
    if (locked.isErr()) return Result<RID>::err(locked.error());
    // RIDs should only reference data pages, not the header page.
    if (rid.page_id == header_page_id_) {
        return Result<RID>::err(Error::recordNotFound("RID does not refer to a live row"));
    }

    std::vector<std::byte> buffer(schema_.rowSize());
    auto serialize_result = row.serialize(schema_, buffer.data());
    if (serialize_result.isErr()) {
        return Result<RID>::err(serialize_result.error());
    }
    const uint16_t new_size = static_cast<uint16_t>(serialize_result.take());

    {
        auto guard_result = bpm_->fetchWrite(rid.page_id);
        if (guard_result.isErr()) {
            return Result<RID>::err(guard_result.error());
        }
        auto guard = guard_result.take();

        // Check before dirtying: mutablePage() would mark the frame dirty even on
        // a failed update otherwise.
        if (rid.slot_num >= heap_page::slotCount(guard.page())) {
            return Result<RID>::err(Error::recordNotFound("RID does not refer to a live row"));
        }
        heap_page::SlotEntry slot = heap_page::slotAt(guard.page(), rid.slot_num);
        if (slot.isDeleted()) {
            return Result<RID>::err(Error::recordNotFound("RID does not refer to a live row"));
        }

        if (new_size <= slot.actualLength()) {
            auto saved = recordBefore(txn, guard.page(), rid);
            if (saved.isErr()) return Result<RID>::err(saved.error());
            heap_page::updateRecord(guard.mutablePage(), rid.slot_num, buffer.data(), new_size);
            return Result<RID>::ok(rid);
        }
        // The new record is too big for its slot, so it has to move. Fall through
        // with the guard released -- see below.
    }

    // REENTRANCY: the write guard above MUST be out of scope before this point.
    // insertRow() takes its own fetchWrite(last_page_id_), and rid.page_id ==
    // last_page_id_ is the ordinary case for a recently-appended row; holding
    // both would self-deadlock on the frame's latch.
    auto insert_result = insertRow(row, txn);
    if (insert_result.isErr()) {
        return Result<RID>::err(insert_result.error());
    }
    const RID new_rid = insert_result.take();

    auto delete_result = deleteRow(rid, txn);
    if (delete_result.isErr()) {
        return Result<RID>::err(delete_result.error());
    }
    return Result<RID>::ok(new_rid);
}

Result<void> TableHeap::deleteRow(RID rid, transaction::Transaction* txn) {
    auto locked = lockRow(txn, rid, true);
    if (locked.isErr()) return locked;
    // RIDs should only reference data pages, not the header page.
    if (rid.page_id == header_page_id_) {
        return Result<void>::err(Error::recordNotFound("RID does not refer to a live row"));
    }

    auto guard_result = bpm_->fetchWrite(rid.page_id);
    if (guard_result.isErr()) {
        return Result<void>::err(guard_result.error());
    }
    auto guard = guard_result.take();

    // Check before dirtying: mutablePage() would mark the frame dirty even on
    // a failed delete otherwise.
    if (rid.slot_num >= heap_page::slotCount(guard.page())
        || heap_page::slotAt(guard.page(), rid.slot_num).isDeleted()) {
        return Result<void>::err(Error::recordNotFound("RID does not refer to a live row"));
    }
    auto saved = recordBefore(txn, guard.page(), rid);
    if (saved.isErr()) return saved;
    heap_page::deleteRecord(guard.mutablePage(), rid.slot_num);
    return Result<void>::ok();
}

TableIterator TableHeap::begin(transaction::Transaction* txn) const {
    return TableIterator(bpm_, &schema_, first_page_id_, header_page_id_, txn);
}

Result<LogicalPageId> TableHeap::beginScan(transaction::Transaction* txn,
                                           transaction::LockMode      mode) const {
    if (txn) {
        auto table = txn->lock(transaction::Resource::tableLock(header_page_id_),
                               mode == transaction::LockMode::X ? transaction::LockMode::IX
                                                                : transaction::LockMode::IS);
        if (table.isErr()) return Result<LogicalPageId>::err(table.error());
    }
    return Result<LogicalPageId>::ok(first_page_id_);
}

Result<std::optional<Row>> TableHeap::readSlot(const Page& page, uint16_t slot) const {
    if (slot >= heap_page::slotCount(page)) return Result<std::optional<Row>>::ok(std::nullopt);
    const heap_page::SlotEntry entry = heap_page::slotAt(page, slot);
    if (entry.isDeleted()) return Result<std::optional<Row>>::ok(std::nullopt);
    std::vector<std::byte> buffer(entry.actualLength());
    if (!heap_page::readRecord(page, slot, buffer.data(), entry.actualLength()))
        return Result<std::optional<Row>>::ok(std::nullopt);
    auto row = Row::deserialize(schema_, buffer.data());
    if (row.isErr()) return Result<std::optional<Row>>::err(row.error());
    return Result<std::optional<Row>>::ok(row.take());
}

Result<ScanPageResult> TableHeap::scanPage(LogicalPageId page_id, transaction::Transaction* txn,
                                           const ScanSpec& spec) const {
    using transaction::Resource;
    using Rows = std::vector<ScannedRow>;
    auto fail = [](const Error& error) { return Result<ScanPageResult>::err(error); };
    auto matches = [&](const Row& row) -> Result<bool> {
        return spec.predicate ? spec.predicate(row) : Result<bool>::ok(true);
    };
    auto rowResource = [&](uint16_t slot) { return Resource::row(header_page_id_, page_id, slot); };

    ScanPageResult result;
    std::vector<uint16_t>  must_wait; // foreign X, lock busy, or needs a re-check after locking
    std::vector<ScannedRow> candidates; // not-cheap predicate: copies awaiting evaluation

    // ── Phase 1: under the shared latch. Non-blocking lock calls only. ────────
    {
        auto guard_result = bpm_->fetchRead(page_id);
        if (guard_result.isErr()) return fail(guard_result.error());
        auto guard = guard_result.take();
        result.next_page_id = heap_page::nextPageId(guard.page());
        const uint16_t count = heap_page::slotCount(guard.page());

        // Taken AFTER the latch: a writer that locks a slot later cannot modify the page
        // until we let go of it, so this snapshot stays accurate for as long as we look.
        std::set<uint16_t> foreign;
        if (txn) foreign = txn->locks.slotsExclusivelyHeldByOthers(txn->id, header_page_id_, page_id);

        for (uint16_t slot = 0; slot < count; ++slot) {
            if (foreign.contains(slot)) { must_wait.push_back(slot); continue; }
            auto row = readSlot(guard.page(), slot);
            if (row.isErr()) return fail(row.error());
            if (!row.value()) continue; // tombstone, and nobody else's uncommitted delete

            if (!spec.cheap_predicate) {
                candidates.push_back({slot, RID{page_id, slot}, std::move(*row.value())});
                continue;
            }
            auto matched = matches(*row.value());
            if (matched.isErr()) return fail(matched.error());
            if (!matched.value()) continue; // no lock taken

            if (!txn || txn->locks.tryAcquire(txn->id, rowResource(slot), spec.lock_mode)) {
                result.rows.push_back({slot, RID{page_id, slot}, std::move(*row.value())});
            } else {
                must_wait.push_back(slot);
            }
        }
    }

    // ── Not-cheap predicates run here, with no latch held. ────────────────────
    for (auto& candidate : candidates) {
        auto matched = matches(candidate.row);
        if (matched.isErr()) return fail(matched.error());
        if (!matched.value()) continue;
        if (!txn) result.rows.push_back(std::move(candidate));
        else must_wait.push_back(candidate.slot); // must lock, then re-read and re-check
    }
    std::sort(must_wait.begin(), must_wait.end());

    // ── Phase 2: block for the lock with NO latch held, then re-check. ────────
    for (uint16_t slot : must_wait) {
        // Remember what we held before: only a lock this scan newly took may be given back.
        const bool held_before = txn->locks.heldMode(txn->id, rowResource(slot)).has_value();
        auto locked = txn->lock(rowResource(slot), spec.lock_mode);
        if (locked.isErr()) return fail(locked.error());

        std::optional<Row> row;
        bool               keep = false;
        {
            auto guard_result = bpm_->fetchRead(page_id);
            if (guard_result.isErr()) return fail(guard_result.error());
            auto guard = guard_result.take();
            auto read  = readSlot(guard.page(), slot);
            if (read.isErr()) return fail(read.error());
            row = read.take();
            if (row && spec.cheap_predicate) {
                auto matched = matches(*row);
                if (matched.isErr()) return fail(matched.error());
                keep = matched.value();
            }
        } // the lock now pins the row, so the value cannot change under us from here on
        if (row && !spec.cheap_predicate) {
            auto matched = matches(*row);
            if (matched.isErr()) return fail(matched.error());
            keep = matched.value();
        }

        if (keep) {
            result.rows.push_back({slot, RID{page_id, slot}, std::move(*row)});
        } else if (!held_before) {
            txn->locks.releaseRow(txn->id, rowResource(slot)); // never returned to the user
        }
    }

    std::sort(result.rows.begin(), result.rows.end(),
              [](const ScannedRow& a, const ScannedRow& b) { return a.slot < b.slot; });
    return Result<ScanPageResult>::ok(std::move(result));
}

Result<void> TableHeap::lockRow(transaction::Transaction* txn, RID rid, bool write) {
    if (!txn) return Result<void>::ok();
    using transaction::LockMode;
    using transaction::Resource;
    auto table = txn->lock(Resource::tableLock(header_page_id_), write ? LockMode::IX : LockMode::IS);
    if (table.isErr()) return table;
    return txn->lock(Resource::row(header_page_id_, rid.page_id, rid.slot_num), write ? LockMode::X : LockMode::S);
}

Result<void> TableHeap::recordBefore(transaction::Transaction* txn, const Page& page, RID rid, bool inserted) {
    if (!txn) return Result<void>::ok();
    transaction::UndoRecord record;
    record.table = header_page_id_;
    record.page = rid.page_id;
    record.slot = rid.slot_num;
    record.inserted = inserted;
    if (!inserted) {
        auto slot = heap_page::slotAt(page, rid.slot_num);
        record.offset = slot.offset;
        record.length = slot.length;
        record.bytes.assign(page.raw() + slot.offset, page.raw() + slot.offset + slot.actualLength());
    }
    return txn->record(std::move(record));
}

Result<void> TableHeap::applyUndo(storage::BufferPoolManager& bpm, const transaction::UndoRecord& record) {
    auto fetched = bpm.fetchWrite(record.page);
    if (fetched.isErr()) return Result<void>::err(fetched.error());
    auto guard = fetched.take();
    if (record.slot >= heap_page::slotCount(guard.page())) {
        // A reserved new slot may have failed before publication.
        if (record.inserted) return Result<void>::ok();
        return Result<void>::err(Error::tableCorrupted("Undo slot is missing"));
    }
    auto& page = guard.mutablePage();
    if (record.inserted) {
        heap_page::deleteRecord(page, record.slot);
    } else {
        if (record.offset + record.bytes.size() > storage::PAGE_SIZE)
            return Result<void>::err(Error::tableCorrupted("Invalid undo before-image"));
        std::memcpy(page.raw() + record.offset, record.bytes.data(), record.bytes.size());
        const auto slot_offset = heap_page::HEADER_SIZE + record.slot * heap_page::SLOT_SIZE;
        page.write<uint16_t>(slot_offset, record.offset);
        page.write<uint16_t>(slot_offset + 2, record.length);
    }
    return Result<void>::ok();
}

Result<void> TableHeap::appendNewDataPage() {
    auto new_page_result = bpm_->newPage(file_name_);
    if (new_page_result.isErr()) {
        return Result<void>::err(new_page_result.error());
    }
    auto                 new_guard   = new_page_result.take();
    const LogicalPageId new_page_id = new_guard.pageId();
    heap_page::initNewPage(new_guard.mutablePage());
    new_guard.drop();

    auto old_guard_result = bpm_->fetchWrite(last_page_id_);
    if (old_guard_result.isErr()) {
        return Result<void>::err(old_guard_result.error());
    }
    auto old_guard = old_guard_result.take();
    heap_page::setNextPageId(old_guard.mutablePage(), new_page_id);
    old_guard.drop();

    auto header_result = bpm_->fetchWrite(header_page_id_);
    if (header_result.isErr()) {
        return Result<void>::err(header_result.error());
    }
    auto   header_guard = header_result.take();
    Page&  header_page  = header_guard.mutablePage();
    header_page.write<LogicalPageId>(LAST_PAGE_ID_OFFSET, new_page_id);
    header_page.write<uint32_t>(PAGE_COUNT_OFFSET, header_page.read<uint32_t>(PAGE_COUNT_OFFSET) + 1);
    header_guard.drop();

    last_page_id_ = new_page_id;
    return Result<void>::ok();
}

} // namespace access_method
