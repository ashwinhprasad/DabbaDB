// tests/planner/catalog_test.cpp
//
// The planner against a real SystemCatalog (via SystemCatalogReader) on a real buffer
// pool, to prove the adapter and the catalog's own error codes line up with what the
// Binder expects. Everything else uses the in-memory FakeCatalog.
#include <gtest/gtest.h>

#include "access_method/heap/table_heap.h"
#include "access_method/schema/schema.h"
#include "catalog/system_catalog.h"
#include "planner_test_util.h"
#include "storage/buffer_pool/buffer_pool_manager.h"
#include "storage/disk/disk_manager.h"
#include "storage/page_directory/array_page_directory.h"

#include <filesystem>
#include <memory>

using namespace planner_test;
namespace fs = std::filesystem;

namespace {
constexpr storage::BufferPoolManager::Duration NO_FLUSHER{0};
}

class PlannerRealCatalogTest : public ::testing::Test {
protected:
    void SetUp() override {
        test_dir_ = fs::temp_directory_path() / "dabbadb_planner_tests";
        fs::remove_all(test_dir_);
        fs::create_directories(test_dir_);

        dm_ = std::make_unique<storage::DiskManager>();
        auto directory = storage::ArrayPageDirectory::open(*dm_, test_dir_);
        ASSERT_TRUE(directory.isOk()) << directory.error().message;
        directory_ = directory.take();
        bpm_       = std::make_unique<storage::BufferPoolManager>(16, *dm_, *directory_, NO_FLUSHER);

        auto catalog = catalog::SystemCatalog::bootstrap(*bpm_, *directory_);
        ASSERT_TRUE(catalog.isOk()) << catalog.error().message;
        catalog_ = std::make_unique<catalog::SystemCatalog>(catalog.take());
        reader_  = std::make_unique<planner::SystemCatalogReader>(*catalog_);

        auto schema = access_method::Schema::create({
            {"id", access_method::ColumnType::INT32, 0},
            {"name", access_method::ColumnType::VARCHAR, 16},
        });
        ASSERT_TRUE(schema.isOk());
        auto heap = access_method::TableHeap::create(*bpm_, schema.value(), "table_people");
        ASSERT_TRUE(heap.isOk()) << heap.error().message;
        auto registered =
            catalog_->registerTable("people", "table_people", heap.value().tableId(), schema.value());
        ASSERT_TRUE(registered.isOk()) << registered.error().message;
    }

    void TearDown() override {
        reader_.reset();
        catalog_.reset();
        bpm_.reset();
        directory_.reset();
        dm_.reset();
        fs::remove_all(test_dir_);
    }

    std::string run(const std::string& sql) {
        auto parsed = parser::parse(sql);
        if (parsed.isErr()) {
            return "PARSE ERROR " + parsed.error().toString();
        }
        auto planned = planner::planStatement(parsed.value(), *reader_);
        if (planned.isErr()) {
            return std::string("ERROR ") + planner::planErrorKindName(planned.error().kind) +
                   " " + planned.error().toString();
        }
        return planner::toString(*planned.value());
    }

    fs::path                                   test_dir_;
    std::unique_ptr<storage::DiskManager>      dm_;
    std::unique_ptr<storage::PageDirectory>    directory_;
    std::unique_ptr<storage::BufferPoolManager> bpm_;
    std::unique_ptr<catalog::SystemCatalog>    catalog_;
    std::unique_ptr<planner::SystemCatalogReader> reader_;
};

TEST_F(PlannerRealCatalogTest, SelectResolvesAgainstTheRealCatalog) {
    EXPECT_EQ(run("SELECT name FROM people WHERE id > 1"),
              "(project (people.name) (filter (> people.id 1) (scan people)))");
}

TEST_F(PlannerRealCatalogTest, ScanCarriesTheRegisteredFileName) {
    auto parsed  = parser::parse("SELECT id FROM people");
    auto planned = planner::planStatement(parsed.value(), *reader_);
    ASSERT_TRUE(planned.isOk());
    const auto* scan = planner::planAs<planner::LogicalScan>(*planned.value()->childAt(0));
    ASSERT_NE(scan, nullptr);
    EXPECT_EQ(scan->table.file_name, "table_people");
    EXPECT_EQ(scan->table.columns[1].length, 16u);
}

TEST_F(PlannerRealCatalogTest, MissingTableIsTableNotFoundNotACatalogError) {
    EXPECT_EQ(run("SELECT id FROM nope"), "ERROR TableNotFound 1:16: no table named 'nope'");
}

TEST_F(PlannerRealCatalogTest, DmlAndDdl) {
    EXPECT_EQ(run("INSERT INTO people VALUES (1, 'ann')"), "(insert people (row 1 'ann'))");
    EXPECT_EQ(run("UPDATE people SET name = 'bo' WHERE id = 1"),
              "(update people (set name 'bo') (filter (= people.id 1) (scan people)))");
    EXPECT_EQ(run("DELETE FROM people"), "(delete people (scan people))");
    EXPECT_EQ(run("CREATE TABLE people (id INT)").substr(0, 22), "ERROR TableExists 1:14");
    EXPECT_EQ(run("CREATE TABLE IF NOT EXISTS people (id INT)"),
              "(create-table if-not-exists no-op people (id INT32))");
    EXPECT_EQ(run("DROP TABLE people"), "(drop-table people)");
    EXPECT_EQ(run("CREATE TABLE fresh (id INT)"), "(create-table fresh (id INT32))");
}

TEST_F(PlannerRealCatalogTest, SeesATableRegisteredAfterThePlannerWasBuilt) {
    EXPECT_EQ(run("SELECT x FROM later").substr(0, 24), "ERROR TableNotFound 1:15");
    auto schema = access_method::Schema::create({{"x", access_method::ColumnType::INT64, 0}});
    ASSERT_TRUE(schema.isOk());
    auto heap = access_method::TableHeap::create(*bpm_, schema.value(), "table_later");
    ASSERT_TRUE(heap.isOk());
    ASSERT_TRUE(
        catalog_->registerTable("later", "table_later", heap.value().tableId(), schema.value()).isOk());
    EXPECT_EQ(run("SELECT x FROM later"), "(project (later.x) (scan later))");
}
