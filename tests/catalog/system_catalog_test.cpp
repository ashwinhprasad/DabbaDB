// tests/catalog/system_catalog_test.cpp
#include <gtest/gtest.h>
#include "catalog/system_catalog.h"
#include "access_method/schema/column.h"
#include "access_method/schema/schema.h"
#include "access_method/heap/table_heap.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "storage/disk/disk_manager.h"
#include "storage/page_directory/array_page_directory.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

using namespace storage;
using namespace access_method;
using namespace catalog;
namespace fs = std::filesystem;

namespace {
constexpr BufferPoolManager::Duration NO_FLUSHER{0};
} // namespace

// ─── Fixture ─────────────────────────────────────────────────────────────────

class SystemCatalogTest : public ::testing::Test {
protected:
    void SetUp() override {
        test_dir_ = fs::temp_directory_path() / "dabbadb_catalog_tests";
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

    static Schema usersSchema() {
        auto result = Schema::create({
            Column{"id", ColumnType::INT32, 0},
            Column{"name", ColumnType::VARCHAR, 32},
            Column{"balance", ColumnType::DOUBLE, 0},
        });
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    SystemCatalog bootstrapCatalog() {
        auto result = SystemCatalog::bootstrap(*bpm_, *directory_);
        EXPECT_TRUE(result.isOk()) << result.error().message;
        return result.take();
    }

    // Creates a TableHeap the way a real caller would, then registers it.
    TableInfo createAndRegister(SystemCatalog& catalog, const std::string& table_name,
                                 const std::string& file_name, const Schema& schema) {
        auto heap_result = TableHeap::create(*bpm_, schema, file_name);
        EXPECT_TRUE(heap_result.isOk()) << heap_result.error().message;
        TableHeap heap = heap_result.take();

        auto register_result = catalog.registerTable(table_name, file_name, heap.tableId(), schema);
        EXPECT_TRUE(register_result.isOk()) << register_result.error().message;

        auto info_result = catalog.getTableInfo(table_name);
        EXPECT_TRUE(info_result.isOk()) << info_result.error().message;
        return info_result.take();
    }

    fs::path                            test_dir_;
    DiskManager                         dm_;
    std::unique_ptr<ArrayPageDirectory> directory_;
    std::unique_ptr<BufferPoolManager>  bpm_;
};

// ─── Bootstrap / open ─────────────────────────────────────────────────────────

TEST_F(SystemCatalogTest, BootstrapThenOpenReopensCleanly) {
    { SystemCatalog catalog = bootstrapCatalog(); }

    auto open_result = SystemCatalog::open(*bpm_);
    ASSERT_TRUE(open_result.isOk()) << open_result.error().message;

    SystemCatalog catalog = open_result.take();
    auto          list_result = catalog.listTables();
    ASSERT_TRUE(list_result.isOk()) << list_result.error().message;
    EXPECT_TRUE(list_result.value().empty());
}

TEST_F(SystemCatalogTest, BootstrapFailsIfPageDirectoryNotEmpty) {
    ASSERT_TRUE(bpm_->newPage("scratch").isOk());

    auto result = SystemCatalog::bootstrap(*bpm_, *directory_);
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::CatalogCorrupted);
}

// ─── registerTable / listTables ──────────────────────────────────────────────

TEST_F(SystemCatalogTest, RegisterAndListTables) {
    SystemCatalog catalog = bootstrapCatalog();
    createAndRegister(catalog, "users", "table_users", usersSchema());
    createAndRegister(catalog, "orders", "table_orders", usersSchema());

    auto list_result = catalog.listTables();
    ASSERT_TRUE(list_result.isOk()) << list_result.error().message;
    std::vector<std::string> names = list_result.take();
    std::sort(names.begin(), names.end());
    EXPECT_EQ(names, (std::vector<std::string>{"orders", "users"}));
}

TEST_F(SystemCatalogTest, RegisterDuplicateTableNameFails) {
    SystemCatalog catalog = bootstrapCatalog();
    createAndRegister(catalog, "users", "table_users", usersSchema());

    auto heap_result = TableHeap::create(*bpm_, usersSchema(), "table_users_2");
    ASSERT_TRUE(heap_result.isOk()) << heap_result.error().message;
    TableHeap heap = heap_result.take();

    auto register_result =
        catalog.registerTable("users", "table_users_2", heap.tableId(), usersSchema());
    ASSERT_TRUE(register_result.isErr());
    EXPECT_EQ(register_result.error().code, Error::Code::DuplicateTable);
}

// ─── getTableInfo ─────────────────────────────────────────────────────────────

TEST_F(SystemCatalogTest, GetTableInfoReturnsColumnsInDeclaredOrder) {
    SystemCatalog catalog = bootstrapCatalog();
    TableInfo      info    = createAndRegister(catalog, "users", "table_users", usersSchema());

    EXPECT_EQ(info.table_name, "users");
    EXPECT_EQ(info.file_name, "table_users");
    ASSERT_EQ(info.columns.size(), 3u);
    EXPECT_EQ(info.columns[0].name, "id");
    EXPECT_EQ(info.columns[0].type, ColumnType::INT32);
    EXPECT_EQ(info.columns[1].name, "name");
    EXPECT_EQ(info.columns[1].type, ColumnType::VARCHAR);
    EXPECT_EQ(info.columns[1].length, 32u);
    EXPECT_EQ(info.columns[2].name, "balance");
    EXPECT_EQ(info.columns[2].type, ColumnType::DOUBLE);
}

TEST_F(SystemCatalogTest, GetTableInfoUnknownTableFails) {
    SystemCatalog catalog = bootstrapCatalog();

    auto result = catalog.getTableInfo("does_not_exist");
    ASSERT_TRUE(result.isErr());
    EXPECT_EQ(result.error().code, Error::Code::TableNotFound);
}

// ─── Round trip through TableHeap ─────────────────────────────────────────────

TEST_F(SystemCatalogTest, RegisteredTableRoundTripsThroughTableHeap) {
    SystemCatalog catalog = bootstrapCatalog();
    TableInfo      info    = createAndRegister(catalog, "users", "table_users", usersSchema());

    auto reopen_result = TableHeap::open(*bpm_, info.table_id, info.file_name);
    ASSERT_TRUE(reopen_result.isOk()) << reopen_result.error().message;
    TableHeap heap = reopen_result.take();

    Row row(std::vector<Value>{int32_t{1}, std::string{"alice"}, 100.0});
    auto insert_result = heap.insertRow(row);
    ASSERT_TRUE(insert_result.isOk()) << insert_result.error().message;

    auto get_result = heap.getRow(insert_result.value());
    ASSERT_TRUE(get_result.isOk()) << get_result.error().message;
    EXPECT_EQ(get_result.value(), row);
}

// ─── Simulated upper-layer usage ──────────────────────────────────────────────

// Mimics how a query executor would resolve "SELECT name FROM users LIMIT 2":
// look the table up by name, resolve the requested column to an ordinal
// position from the catalog's schema (no hardcoded index), then open the
// underlying TableHeap using only what the catalog handed back and scan the
// first few rows, projecting just that one column.
TEST_F(SystemCatalogTest, QueryExecutorLooksUpColumnByNameThenScansFirstRows) {
    SystemCatalog catalog = bootstrapCatalog();
    TableInfo     info    = createAndRegister(catalog, "users", "table_users", usersSchema());

    // Some earlier loader step already populated the table.
    {
        auto heap_result = TableHeap::open(*bpm_, info.table_id, info.file_name);
        ASSERT_TRUE(heap_result.isOk()) << heap_result.error().message;
        TableHeap heap = heap_result.take();

        ASSERT_TRUE(
            heap.insertRow(Row(std::vector<Value>{int32_t{1}, std::string{"alice"}, 100.0})).isOk());
        ASSERT_TRUE(
            heap.insertRow(Row(std::vector<Value>{int32_t{2}, std::string{"bob"}, 250.5})).isOk());
        ASSERT_TRUE(
            heap.insertRow(Row(std::vector<Value>{int32_t{3}, std::string{"carol"}, 75.25})).isOk());
    }

    // --- from here on, this is all a query executor would ever do ---

    // 1. Resolve "users" -> location + schema via the catalog only.
    auto table_info_result = catalog.getTableInfo("users");
    ASSERT_TRUE(table_info_result.isOk()) << table_info_result.error().message;
    TableInfo table_info = table_info_result.take();

    // 2. Resolve the requested column ("name") to its ordinal position.
    const std::string target_column = "name";
    auto              column_it =
        std::find_if(table_info.columns.begin(), table_info.columns.end(),
                     [&](const ColumnInfo& c) { return c.name == target_column; });
    ASSERT_NE(column_it, table_info.columns.end());
    const auto column_index =
        static_cast<std::size_t>(column_it - table_info.columns.begin());

    // 3. Open the table using only what the catalog handed back.
    auto heap_result = TableHeap::open(*bpm_, table_info.table_id, table_info.file_name);
    ASSERT_TRUE(heap_result.isOk()) << heap_result.error().message;
    TableHeap heap = heap_result.take();

    // 4. Scan the first few rows, projecting only the resolved column.
    constexpr int            kRowLimit = 2;
    std::vector<std::string> names;
    int                      rows_seen = 0;
    for (auto it = heap.begin(); it.isValid() && rows_seen < kRowLimit; it.next(), ++rows_seen) {
        auto row_result = it.row();
        ASSERT_TRUE(row_result.isOk()) << row_result.error().message;
        names.push_back(std::get<std::string>(row_result.value().get(column_index)));
    }

    EXPECT_EQ(names, (std::vector<std::string>{"alice", "bob"}));
}
