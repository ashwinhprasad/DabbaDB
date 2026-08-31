// tests/access_method/table_heap_test.cpp
#include <gtest/gtest.h>
#include "access_method/heap/table_heap.h"
#include "access_method/schema/row.h"
#include "access_method/schema/schema.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "storage/disk/disk_manager.h"
#include "storage/page_directory/array_page_directory.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

using namespace storage;
using namespace access_method;
namespace fs = std::filesystem;

namespace {
constexpr BufferPoolManager::Duration NO_FLUSHER{0};
} // namespace

// ─── Fixture ─────────────────────────────────────────────────────────────────

class TableHeapTest : public ::testing::Test {
protected:
    void SetUp() override {
        test_dir_ = fs::temp_directory_path() / "dabbadb_access_method_tests";
        fs::remove_all(test_dir_);
        fs::create_directories(test_dir_);

        auto directory_result = ArrayPageDirectory::open(dm_, test_dir_);
        ASSERT_TRUE(directory_result.isOk()) << directory_result.error().message;
        directory_ = directory_result.take();

        bpm_ = std::make_unique<BufferPoolManager>(16, dm_, *directory_, NO_FLUSHER);
    }

    void TearDown() override {
        bpm_.reset();
        directory_.reset();
        fs::remove_all(test_dir_);
    }

    // id: INT32, name: CHAR(16), score: DOUBLE, active: BOOLEAN
    static Schema sampleSchema() {
        auto result = Schema::create({
            Column{"id", ColumnType::INT32, 0},
            Column{"name", ColumnType::CHAR, 16},
            Column{"score", ColumnType::DOUBLE, 0},
            Column{"active", ColumnType::BOOLEAN, 0},
        });
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    TableHeap createSampleTable() {
        auto result = TableHeap::create(*bpm_, sampleSchema(), "test_table");
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    fs::path                            test_dir_;
    DiskManager                         dm_;
    std::unique_ptr<ArrayPageDirectory> directory_;
    std::unique_ptr<BufferPoolManager>  bpm_;
};

// ─── Insert / get / delete ────────────────────────────────────────────────────

TEST_F(TableHeapTest, InsertThenGetRoundtrips) {
    TableHeap heap = createSampleTable();

    Row row(std::vector<Value>{int32_t{1}, std::string{"alice"}, 3.5, true});
    auto insert_result = heap.insertRow(row);
    ASSERT_TRUE(insert_result.isOk()) << insert_result.error().message;
    RID rid = insert_result.take();

    auto get_result = heap.getRow(rid);
    ASSERT_TRUE(get_result.isOk()) << get_result.error().message;
    EXPECT_EQ(get_result.value(), row);
}

TEST_F(TableHeapTest, GetUnknownRidFails) {
    TableHeap heap = createSampleTable();

    auto result = heap.getRow(RID{heap.tableId(), 999});
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::RecordNotFound);
}

TEST_F(TableHeapTest, DeleteRowThenGetFails) {
    TableHeap heap = createSampleTable();

    Row  row(std::vector<Value>{int32_t{1}, std::string{"bob"}, 1.0, false});
    RID  rid = heap.insertRow(row).take();

    auto delete_result = heap.deleteRow(rid);
    ASSERT_TRUE(delete_result.isOk()) << delete_result.error().message;

    auto get_result = heap.getRow(rid);
    ASSERT_TRUE(get_result.isErr());
    EXPECT_EQ(get_result.error().code, Error::Code::RecordNotFound);

    // Deleting an already-deleted row fails too.
    auto second_delete = heap.deleteRow(rid);
    ASSERT_TRUE(second_delete.isErr());
    EXPECT_EQ(second_delete.error().code, Error::Code::RecordNotFound);
}

TEST_F(TableHeapTest, DeletedSlotIsReusedByNextInsert) {
    TableHeap heap = createSampleTable();

    RID first = heap.insertRow(Row(std::vector<Value>{int32_t{1}, std::string{"a"}, 1.0, true})).take();
    ASSERT_TRUE(heap.deleteRow(first).isOk());

    RID second = heap.insertRow(Row(std::vector<Value>{int32_t{2}, std::string{"b"}, 2.0, false})).take();
    EXPECT_EQ(second.page_id, first.page_id);
    EXPECT_EQ(second.slot_num, first.slot_num);
}

TEST_F(TableHeapTest, InsertRowSchemaMismatchIsRejected) {
    TableHeap heap = createSampleTable();

    auto result = heap.insertRow(Row(std::vector<Value>{int32_t{1}})); // wrong column count
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::InvalidRow);
}

TEST_F(TableHeapTest, OversizedRowRejectedAtCreate) {
    auto schema_result = Schema::create({Column{"blob", ColumnType::CHAR, 5000}});
    ASSERT_TRUE(schema_result.isOk()) << schema_result.error().message;

    auto create_result = TableHeap::create(*bpm_, schema_result.take(), "oversized_test");
    ASSERT_TRUE(create_result.isErr());
    EXPECT_EQ(create_result.error().code, Error::Code::RecordTooLarge);
}

// ─── Create / reopen (no catalog yet: the caller keeps the table id) ─────────

TEST_F(TableHeapTest, CreateThenReopenPreservesSchemaAndRows) {
    TableHeap heap = createSampleTable();
    const LogicalPageId table_id = heap.tableId();

    Row row(std::vector<Value>{int32_t{7}, std::string{"carol"}, 9.5, true});
    RID rid = heap.insertRow(row).take();

    auto reopen_result = TableHeap::open(*bpm_, table_id, "test_table");
    ASSERT_TRUE(reopen_result.isOk()) << reopen_result.error().message;
    TableHeap reopened = reopen_result.take();

    EXPECT_EQ(reopened.schema().columnCount(), heap.schema().columnCount());
    EXPECT_EQ(reopened.schema().rowSize(), heap.schema().rowSize());

    auto get_result = reopened.getRow(rid);
    ASSERT_TRUE(get_result.isOk()) << get_result.error().message;
    EXPECT_EQ(get_result.value(), row);
}

TEST_F(TableHeapTest, OpenWithWrongPageFailsWithTableCorrupted) {
    // header page id points at the data page instead of the header page.
    TableHeap heap = createSampleTable();
    RID       rid  = heap.insertRow(Row(std::vector<Value>{int32_t{1}, std::string{"x"}, 0.0, true})).take();

    auto result = TableHeap::open(*bpm_, rid.page_id, "test_table");
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::TableCorrupted);
}

// ─── Scanning / filtering ─────────────────────────────────────────────────────

TEST_F(TableHeapTest, ScanSkipsDeletedRows) {
    TableHeap heap = createSampleTable();

    RID r0 = heap.insertRow(Row(std::vector<Value>{int32_t{0}, std::string{"a"}, 0.0, true})).take();
    RID r1 = heap.insertRow(Row(std::vector<Value>{int32_t{1}, std::string{"b"}, 0.0, true})).take();
    RID r2 = heap.insertRow(Row(std::vector<Value>{int32_t{2}, std::string{"c"}, 0.0, true})).take();
    (void)r0;
    (void)r2;
    ASSERT_TRUE(heap.deleteRow(r1).isOk());

    std::vector<int32_t> ids_seen;
    for (auto it = heap.begin(); it.isValid(); it.next()) {
        auto row_result = it.row();
        ASSERT_TRUE(row_result.isOk()) << row_result.error().message;
        ids_seen.push_back(std::get<int32_t>(row_result.value().get(0)));
    }
    EXPECT_EQ(ids_seen, (std::vector<int32_t>{0, 2}));
}

TEST_F(TableHeapTest, ScanAllRowsAcrossMultiplePages) {
    // A wide CHAR column keeps records-per-page small so a modest row count
    // still forces the heap to span several data pages.
    auto schema_result = Schema::create({
        Column{"id", ColumnType::INT32, 0},
        Column{"payload", ColumnType::CHAR, 1000},
    });
    ASSERT_TRUE(schema_result.isOk()) << schema_result.error().message;

    auto create_result = TableHeap::create(*bpm_, schema_result.take(), "scan_test");
    ASSERT_TRUE(create_result.isOk()) << create_result.error().message;
    TableHeap heap = create_result.take();

    constexpr int kRowCount = 20;
    for (int i = 0; i < kRowCount; ++i) {
        auto insert_result =
            heap.insertRow(Row(std::vector<Value>{int32_t{i}, std::string(10, 'x')}));
        ASSERT_TRUE(insert_result.isOk()) << insert_result.error().message;
    }

    std::vector<int32_t> ids_seen;
    for (auto it = heap.begin(); it.isValid(); it.next()) {
        auto row_result = it.row();
        ASSERT_TRUE(row_result.isOk()) << row_result.error().message;
        ids_seen.push_back(std::get<int32_t>(row_result.value().get(0)));
    }

    ASSERT_EQ(ids_seen.size(), static_cast<std::size_t>(kRowCount));
    for (int i = 0; i < kRowCount; ++i) {
        EXPECT_EQ(ids_seen[static_cast<std::size_t>(i)], i);
    }
}

TEST_F(TableHeapTest, FilterRowsByPredicateWhileScanning) {
    TableHeap heap = createSampleTable();

    for (int i = 0; i < 10; ++i) {
        Row row(std::vector<Value>{int32_t{i}, std::string{"row"}, static_cast<double>(i), i % 2 == 0});
        ASSERT_TRUE(heap.insertRow(row).isOk());
    }

    // Caller applies the filter while iterating; TableIterator itself has no
    // predicate concept.
    std::vector<int32_t> matching;
    for (auto it = heap.begin(); it.isValid(); it.next()) {
        auto row_result = it.row();
        ASSERT_TRUE(row_result.isOk()) << row_result.error().message;
        const Row& row = row_result.value();
        if (std::get<double>(row.get(2)) > 5.0) {
            matching.push_back(std::get<int32_t>(row.get(0)));
        }
    }
    EXPECT_EQ(matching, (std::vector<int32_t>{6, 7, 8, 9}));
}

// ─── VARCHAR tests ────────────────────────────────────────────────────────────

TEST_F(TableHeapTest, InsertAndGetRowsWithVarChar) {
    auto schema_result = Schema::create({
        Column{"id", ColumnType::INT32, 0},
        Column{"name", ColumnType::VARCHAR, 50},
        Column{"email", ColumnType::VARCHAR, 100},
    });
    ASSERT_TRUE(schema_result.isOk()) << schema_result.error().message;

    auto create_result = TableHeap::create(*bpm_, schema_result.take(), "varchar_test");
    ASSERT_TRUE(create_result.isOk()) << create_result.error().message;
    TableHeap heap = create_result.take();

    // Insert rows with different VARCHAR lengths
    std::vector<Row> rows = {
        Row(std::vector<Value>{int32_t{1}, std::string{"Alice"}, std::string{"alice@example.com"}}),
        Row(std::vector<Value>{int32_t{2}, std::string{"Bob"}, std::string{"bob@test.org"}}),
        Row(std::vector<Value>{int32_t{3}, std::string{""}, std::string{""}}), // empty strings
        Row(std::vector<Value>{int32_t{4}, std::string(50, 'x'), std::string(100, 'y')}), // max length
    };

    std::vector<RID> rids;
    for (const auto& row : rows) {
        auto insert_result = heap.insertRow(row);
        ASSERT_TRUE(insert_result.isOk()) << insert_result.error().message;
        rids.push_back(insert_result.take());
    }

    // Verify we can retrieve all rows correctly
    for (std::size_t i = 0; i < rows.size(); ++i) {
        auto get_result = heap.getRow(rids[i]);
        ASSERT_TRUE(get_result.isOk()) << get_result.error().message;
        EXPECT_EQ(get_result.value(), rows[i]);
    }
}

TEST_F(TableHeapTest, VarCharSlotReuseAfterDeletion) {
    auto schema_result = Schema::create({
        Column{"id", ColumnType::INT32, 0},
        Column{"data", ColumnType::VARCHAR, 100},
    });
    ASSERT_TRUE(schema_result.isOk());

    auto heap_result = TableHeap::create(*bpm_, schema_result.take(), "varchar_reuse_test");
    ASSERT_TRUE(heap_result.isOk());
    TableHeap heap = heap_result.take();

    // Insert a row with a long VARCHAR
    Row long_row(std::vector<Value>{int32_t{1}, std::string(80, 'a')});
    RID long_rid = heap.insertRow(long_row).take();

    // Insert a row with a short VARCHAR
    Row short_row(std::vector<Value>{int32_t{2}, std::string{"short"}});
    RID short_rid = heap.insertRow(short_row).take();

    // Delete the long row
    ASSERT_TRUE(heap.deleteRow(long_rid).isOk());

    // Insert a new row with medium length - should reuse the long row's slot
    Row medium_row(std::vector<Value>{int32_t{3}, std::string(50, 'b')});
    RID medium_rid = heap.insertRow(medium_row).take();

    // The slot should be reused (same page and slot number)
    EXPECT_EQ(medium_rid.page_id, long_rid.page_id);
    EXPECT_EQ(medium_rid.slot_num, long_rid.slot_num);

    // Verify the medium row is correct
    auto get_result = heap.getRow(medium_rid);
    ASSERT_TRUE(get_result.isOk());
    EXPECT_EQ(get_result.value(), medium_row);

    // Short row should still be intact
    get_result = heap.getRow(short_rid);
    ASSERT_TRUE(get_result.isOk());
    EXPECT_EQ(get_result.value(), short_row);
}

TEST_F(TableHeapTest, VarCharRowTooLargeForSlotNotReused) {
    auto schema_result = Schema::create({
        Column{"id", ColumnType::INT32, 0},
        Column{"data", ColumnType::VARCHAR, 100},
    });
    ASSERT_TRUE(schema_result.isOk());

    auto heap_result = TableHeap::create(*bpm_, schema_result.take(), "varchar_no_reuse_test");
    ASSERT_TRUE(heap_result.isOk());
    TableHeap heap = heap_result.take();

    // Insert and delete a row with short VARCHAR
    Row short_row(std::vector<Value>{int32_t{1}, std::string(10, 'a')});
    RID short_rid = heap.insertRow(short_row).take();
    ASSERT_TRUE(heap.deleteRow(short_rid).isOk());

    // Try to insert a row with longer VARCHAR - won't fit in the deleted slot
    Row long_row(std::vector<Value>{int32_t{2}, std::string(50, 'b')});
    RID long_rid = heap.insertRow(long_row).take();

    // Should get a different slot (can't reuse the short one)
    EXPECT_NE(long_rid.slot_num, short_rid.slot_num);

    // Verify the row is correct
    auto get_result = heap.getRow(long_rid);
    ASSERT_TRUE(get_result.isOk());
    EXPECT_EQ(get_result.value(), long_row);
}

TEST_F(TableHeapTest, ScanTableWithVarCharRows) {
    auto schema_result = Schema::create({
        Column{"id", ColumnType::INT32, 0},
        Column{"name", ColumnType::VARCHAR, 50},
    });
    ASSERT_TRUE(schema_result.isOk());

    auto heap_result = TableHeap::create(*bpm_, schema_result.take(), "varchar_scan_test");
    ASSERT_TRUE(heap_result.isOk());
    TableHeap heap = heap_result.take();

    // Insert multiple rows with varying lengths
    for (int i = 0; i < 20; ++i) {
        std::string name = "user_" + std::to_string(i);
        Row row(std::vector<Value>{int32_t{i}, name});
        ASSERT_TRUE(heap.insertRow(row).isOk());
    }

    // Scan all rows
    std::vector<int32_t> ids_seen;
    for (auto it = heap.begin(); it.isValid(); it.next()) {
        auto row_result = it.row();
        ASSERT_TRUE(row_result.isOk()) << row_result.error().message;
        ids_seen.push_back(std::get<int32_t>(row_result.value().get(0)));
    }

    ASSERT_EQ(ids_seen.size(), 20u);
    for (int i = 0; i < 20; ++i) {
        EXPECT_EQ(ids_seen[static_cast<std::size_t>(i)], i);
    }
}

TEST_F(TableHeapTest, ReopenTableWithVarCharPreservesData) {
    auto schema_result = Schema::create({
        Column{"id", ColumnType::INT32, 0},
        Column{"description", ColumnType::VARCHAR, 200},
    });
    ASSERT_TRUE(schema_result.isOk());

    auto heap_result = TableHeap::create(*bpm_, schema_result.take(), "varchar_reopen_test");
    ASSERT_TRUE(heap_result.isOk());
    TableHeap heap = heap_result.take();
    const LogicalPageId table_id = heap.tableId();

    // Insert some VARCHAR rows
    std::vector<Row> rows = {
        Row(std::vector<Value>{int32_t{1}, std::string{"Short"}}),
        Row(std::vector<Value>{int32_t{2}, std::string(150, 'x')}),
        Row(std::vector<Value>{int32_t{3}, std::string{""}}),
    };

    std::vector<RID> rids;
    for (const auto& row : rows) {
        rids.push_back(heap.insertRow(row).take());
    }

    // Reopen the table
    auto reopen_result = TableHeap::open(*bpm_, table_id, "varchar_reopen_test");
    ASSERT_TRUE(reopen_result.isOk()) << reopen_result.error().message;
    TableHeap reopened = reopen_result.take();

    // Verify all rows are still there and correct
    for (std::size_t i = 0; i < rows.size(); ++i) {
        auto get_result = reopened.getRow(rids[i]);
        ASSERT_TRUE(get_result.isOk()) << get_result.error().message;
        EXPECT_EQ(get_result.value(), rows[i]);
    }
}

// ─── Physical file isolation ──────────────────────────────────────────────────

TEST_F(TableHeapTest, MultipleTablesGetSeparatePhysicalFiles) {
    // Verifies that each table gets its own physical file when created with
    // different file names.
    
    // Create first table
    auto schema1 = Schema::create({Column{"id", ColumnType::INT32, 0}});
    ASSERT_TRUE(schema1.isOk());
    auto table1_result = TableHeap::create(*bpm_, schema1.take(), "table_1");
    ASSERT_TRUE(table1_result.isOk());
    TableHeap table1 = table1_result.take();
    
    // Create second table
    auto schema2 = Schema::create({Column{"value", ColumnType::INT32, 0}});
    ASSERT_TRUE(schema2.isOk());
    auto table2_result = TableHeap::create(*bpm_, schema2.take(), "table_2");
    ASSERT_TRUE(table2_result.isOk());
    TableHeap table2 = table2_result.take();
    
    // Get physical locations by resolving the header page ids
    auto loc1_result = directory_->resolve(table1.tableId());
    ASSERT_TRUE(loc1_result.isOk());
    auto loc2_result = directory_->resolve(table2.tableId());
    ASSERT_TRUE(loc2_result.isOk());
    
    // Verify: Different tables are in different physical files
    EXPECT_NE(loc1_result.value().file_path, loc2_result.value().file_path)
        << "Table 1 in " << loc1_result.value().file_path
        << ", Table 2 in " << loc2_result.value().file_path;
    
    // Also verify the file names match what we requested
    EXPECT_TRUE(loc1_result.value().file_path.string().find("table_1.dbb") != std::string::npos)
        << "Table 1 should be in table_1.dbb but is in " << loc1_result.value().file_path;
    EXPECT_TRUE(loc2_result.value().file_path.string().find("table_2.dbb") != std::string::npos)
        << "Table 2 should be in table_2.dbb but is in " << loc2_result.value().file_path;
}

// ─── updateRow ────────────────────────────────────────────────────────────────

TEST_F(TableHeapTest, UpdateRowRewritesAFixedSizeRowInPlaceAndKeepsItsRid) {
    // sampleSchema() has no VARCHAR column, so every row serializes to exactly
    // rowSize() bytes and the new record always fits its existing slot.
    TableHeap heap = createSampleTable();

    auto insert_result = heap.insertRow(
        Row(std::vector<Value>{int32_t{1}, std::string{"alice"}, 3.5, true}));
    ASSERT_TRUE(insert_result.isOk()) << insert_result.error().message;
    RID original = insert_result.take();

    Row updated(std::vector<Value>{int32_t{2}, std::string{"bob"}, 9.5, false});
    auto update_result = heap.updateRow(original, updated);
    ASSERT_TRUE(update_result.isOk()) << update_result.error().message;
    EXPECT_TRUE(update_result.value() == original);

    auto get_result = heap.getRow(original);
    ASSERT_TRUE(get_result.isOk()) << get_result.error().message;
    EXPECT_EQ(get_result.value(), updated);
}

TEST_F(TableHeapTest, UpdateRowOnTheLastPageDoesNotDeadlock) {
    // The relocating path calls insertRow(), which takes its own write latch on
    // last_page_id_. A freshly inserted row lives on exactly that page, so the
    // existing guard must be dropped first or this self-deadlocks.
    auto schema_result = Schema::create({
        Column{"id", ColumnType::INT32, 0},
        Column{"data", ColumnType::VARCHAR, 100},
    });
    ASSERT_TRUE(schema_result.isOk()) << schema_result.error().message;
    auto heap_result = TableHeap::create(*bpm_, schema_result.take(), "update_last_page");
    ASSERT_TRUE(heap_result.isOk()) << heap_result.error().message;
    TableHeap heap = heap_result.take();

    auto insert_result =
        heap.insertRow(Row(std::vector<Value>{int32_t{1}, std::string{"short"}}));
    ASSERT_TRUE(insert_result.isOk()) << insert_result.error().message;
    RID rid = insert_result.take();

    // Growing the value forces the relocating path on the very page the row
    // already lives on -- which is also the table's append target.
    Row grown(std::vector<Value>{int32_t{1}, std::string(90, 'x')});
    auto update_result = heap.updateRow(rid, grown);
    ASSERT_TRUE(update_result.isOk()) << update_result.error().message;

    auto get_result = heap.getRow(update_result.value());
    ASSERT_TRUE(get_result.isOk()) << get_result.error().message;
    EXPECT_EQ(get_result.value(), grown);
}

TEST_F(TableHeapTest, UpdateRowShrinkingAVarCharStaysInPlace) {
    auto schema_result = Schema::create({
        Column{"id", ColumnType::INT32, 0},
        Column{"data", ColumnType::VARCHAR, 100},
    });
    ASSERT_TRUE(schema_result.isOk()) << schema_result.error().message;
    auto heap_result = TableHeap::create(*bpm_, schema_result.take(), "update_shrink");
    ASSERT_TRUE(heap_result.isOk()) << heap_result.error().message;
    TableHeap heap = heap_result.take();

    auto insert_result =
        heap.insertRow(Row(std::vector<Value>{int32_t{1}, std::string(80, 'x')}));
    ASSERT_TRUE(insert_result.isOk()) << insert_result.error().message;
    RID original = insert_result.take();

    Row shrunk(std::vector<Value>{int32_t{1}, std::string{"tiny"}});
    auto update_result = heap.updateRow(original, shrunk);
    ASSERT_TRUE(update_result.isOk()) << update_result.error().message;
    EXPECT_TRUE(update_result.value() == original);

    auto get_result = heap.getRow(original);
    ASSERT_TRUE(get_result.isOk()) << get_result.error().message;
    EXPECT_EQ(get_result.value(), shrunk);
}

TEST_F(TableHeapTest, UpdateRowGrowingAVarCharRelocatesTheRow) {
    auto schema_result = Schema::create({
        Column{"id", ColumnType::INT32, 0},
        Column{"data", ColumnType::VARCHAR, 100},
    });
    ASSERT_TRUE(schema_result.isOk()) << schema_result.error().message;
    auto heap_result = TableHeap::create(*bpm_, schema_result.take(), "update_grow");
    ASSERT_TRUE(heap_result.isOk()) << heap_result.error().message;
    TableHeap heap = heap_result.take();

    // A second row after the first, so the grown record cannot simply extend
    // into free space at its old offset.
    auto first = heap.insertRow(Row(std::vector<Value>{int32_t{1}, std::string{"short"}}));
    ASSERT_TRUE(first.isOk()) << first.error().message;
    RID original = first.take();
    ASSERT_TRUE(heap.insertRow(Row(std::vector<Value>{int32_t{2}, std::string{"other"}})).isOk());

    Row grown(std::vector<Value>{int32_t{1}, std::string(90, 'x')});
    auto update_result = heap.updateRow(original, grown);
    ASSERT_TRUE(update_result.isOk()) << update_result.error().message;
    RID relocated = update_result.take();

    EXPECT_FALSE(relocated == original) << "a grown row must move to a new slot";

    auto get_result = heap.getRow(relocated);
    ASSERT_TRUE(get_result.isOk()) << get_result.error().message;
    EXPECT_EQ(get_result.value(), grown);

    // The old slot is tombstoned, and the table still holds exactly two rows.
    auto old_result = heap.getRow(original);
    ASSERT_TRUE(old_result.isErr());
    EXPECT_EQ(old_result.error().code, Error::Code::RecordNotFound);

    std::size_t live = 0;
    for (auto it = heap.begin(); it.isValid(); it.next()) {
        ++live;
    }
    EXPECT_EQ(live, 2u);
}

TEST_F(TableHeapTest, UpdateRowOnADeletedRidFails) {
    TableHeap heap = createSampleTable();

    auto insert_result = heap.insertRow(
        Row(std::vector<Value>{int32_t{1}, std::string{"alice"}, 3.5, true}));
    ASSERT_TRUE(insert_result.isOk()) << insert_result.error().message;
    RID rid = insert_result.take();
    ASSERT_TRUE(heap.deleteRow(rid).isOk());

    auto result = heap.updateRow(
        rid, Row(std::vector<Value>{int32_t{2}, std::string{"bob"}, 1.0, false}));
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::RecordNotFound);
}

TEST_F(TableHeapTest, UpdateRowOnAnUnknownRidFails) {
    TableHeap heap = createSampleTable();

    auto result = heap.updateRow(
        RID{heap.tableId(), 999},
        Row(std::vector<Value>{int32_t{1}, std::string{"alice"}, 3.5, true}));
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::RecordNotFound);
}

TEST_F(TableHeapTest, UpdateRowRejectsARowThatDoesNotMatchTheSchema) {
    TableHeap heap = createSampleTable();

    auto insert_result = heap.insertRow(
        Row(std::vector<Value>{int32_t{1}, std::string{"alice"}, 3.5, true}));
    ASSERT_TRUE(insert_result.isOk()) << insert_result.error().message;

    auto result = heap.updateRow(insert_result.take(),
                                 Row(std::vector<Value>{int32_t{1}, std::string{"alice"}}));
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::InvalidRow);
}
