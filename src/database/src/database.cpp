// src/database/src/database.cpp
#include "database/database.h"

#include "execution/execution_engine.h"
#include "parser/parser.h"
#include "planner/catalog_reader.h"
#include "planner/logical_optimizer.h"
#include "planner/logical_planner.h"
#include "planner/physical_planner.h"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <exception>

namespace db {

namespace fs = std::filesystem;
using storage::Error;
using storage::Result;

namespace {

// No background flusher: statements flush explicitly, which keeps what is on disk
// deterministic.
constexpr storage::BufferPoolManager::Duration NO_FLUSHER{0};

constexpr const char* LOCK_FILE_NAME = "dabbadb.lock";
constexpr const char* TEMP_DIR_NAME  = "tmp";

const char* commandTag(const parser::Statement& statement) {
    struct Visitor {
        const char* operator()(const parser::SelectStatement&) const { return "SELECT"; }
        const char* operator()(const parser::InsertStatement&) const { return "INSERT"; }
        const char* operator()(const parser::UpdateStatement&) const { return "UPDATE"; }
        const char* operator()(const parser::DeleteStatement&) const { return "DELETE"; }
        const char* operator()(const parser::CreateTableStatement&) const { return "CREATE TABLE"; }
        const char* operator()(const parser::DropTableStatement&) const { return "DROP TABLE"; }
    };
    return std::visit(Visitor{}, statement);
}

QueryError makeError(Stage stage, std::string code, std::string message,
                     std::optional<parser::SourcePos> pos = std::nullopt) {
    return QueryError{stage, std::move(code), std::move(message), pos};
}

double millisSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

} // namespace

Result<std::unique_ptr<Database>> Database::open(Options options) {
    std::unique_ptr<Database> database(new Database(std::move(options)));
    auto opened = database->openFiles();
    if (opened.isErr()) {
        return Result<std::unique_ptr<Database>>::err(opened.error());
    }
    return Result<std::unique_ptr<Database>>::ok(std::move(database));
}

Database::~Database() {
    if (bpm_ != nullptr) {
        (void)bpm_->flushAll();
    }
    context_.reset();
    catalog_.reset();
    bpm_.reset();
    directory_.reset();
    dm_.reset();
    if (lock_fd_ >= 0) {
        ::close(lock_fd_); // releases the flock
    }
}

Result<void> Database::openFiles() {
    const fs::path& data_dir = options_.data_dir;

    std::error_code ec;
    fs::create_directories(data_dir, ec);
    if (ec) {
        return Result<void>::err(
            Error::fileOpenFailed("Cannot create " + data_dir.string() + ": " + ec.message()));
    }

    const fs::path lock_path = data_dir / LOCK_FILE_NAME;
    lock_fd_                 = ::open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (lock_fd_ < 0) {
        return Result<void>::err(Error::fileOpenFailed("Cannot open " + lock_path.string() + ": " +
                                                       std::strerror(errno)));
    }
    if (::flock(lock_fd_, LOCK_EX | LOCK_NB) != 0) {
        return Result<void>::err(Error::fileOpenFailed(
            "The database in " + data_dir.string() + " is already open in another process"));
    }

    const bool existing = fs::exists(data_dir / storage::DIRECTORY_FILE_NAME);

    dm_ = std::make_unique<storage::DiskManager>();
    auto directory_result = storage::ArrayPageDirectory::open(*dm_, data_dir);
    if (directory_result.isErr()) {
        return Result<void>::err(directory_result.error());
    }
    directory_ = directory_result.take();
    bpm_       = std::make_unique<storage::BufferPoolManager>(options_.pool_frames, *dm_, *directory_,
                                                              NO_FLUSHER);

    auto catalog_result = existing ? catalog::SystemCatalog::open(*bpm_)
                                   : catalog::SystemCatalog::bootstrap(*bpm_, *directory_);
    if (catalog_result.isErr()) {
        return Result<void>::err(catalog_result.error());
    }
    catalog_ = std::make_unique<catalog::SystemCatalog>(catalog_result.take());

    // Spill files from a crashed run are garbage: nothing refers to them.
    const fs::path temp_dir = data_dir / TEMP_DIR_NAME;
    fs::remove_all(temp_dir, ec);
    context_ = std::make_unique<execution::ExecutionContext>(*bpm_, *catalog_, temp_dir);

    return bpm_->flushAll();
}

QueryOutcome Database::execute(std::string_view sql) {
    std::lock_guard<std::mutex> lock(mutex_);
    try {
        return run(sql);
    } catch (const std::exception& e) {
        return makeError(Stage::Internal, "Internal", e.what());
    } catch (...) {
        return makeError(Stage::Internal, "Internal", "unknown exception");
    }
}

QueryOutcome Database::run(std::string_view sql) {
    const auto started = std::chrono::steady_clock::now();

    auto parsed = parser::parse(sql);
    if (parsed.isErr()) {
        return makeError(Stage::Parse, "ParseError", parsed.error().message, parsed.error().pos);
    }
    const parser::Statement& statement = parsed.value();
    const bool is_select               = std::holds_alternative<parser::SelectStatement>(statement);

    planner::SystemCatalogReader reader(*catalog_);
    auto                         planned = planner::planStatement(statement, reader);
    if (planned.isErr()) {
        const planner::PlanError& error = planned.error();
        return makeError(Stage::Bind, planner::planErrorKindName(error.kind), error.message, error.pos);
    }
    planner::LogicalPlanRef logical = planner::optimizeLogical(planned.take());

    auto physical = planner::planPhysical(*logical);
    if (physical.isErr()) {
        return makeError(Stage::Plan, errorCodeName(physical.error().code), physical.error().message);
    }
    execution::AbstractPlanNode::Ref root = physical.take();

    QueryResult result;
    result.command_tag = commandTag(statement);

    // A null root is a statement with nothing to run (CREATE TABLE IF NOT EXISTS of an
    // existing table, ...): it succeeds and touches 0 rows.
    if (root != nullptr) {
        execution::ExecutionEngine engine(context_.get());
        auto                       run = engine.execute(root.get());

        // DML and DDL have already hit the buffer pool even if a later step failed.
        Result<void> flushed = is_select ? Result<void>::ok() : bpm_->flushAll();

        if (run.isErr()) {
            return makeError(Stage::Execute, errorCodeName(run.error().code), run.error().message);
        }
        if (flushed.isErr()) {
            result.warning = "Flushing to disk failed: " + flushed.error().message;
        }

        std::vector<access_method::Row> rows = run.take();
        if (is_select) {
            result.columns    = root->outputSchema().columns();
            result.total_rows = rows.size();
            result.truncated  = rows.size() > options_.max_result_rows;
            if (result.truncated) {
                rows.resize(options_.max_result_rows);
            }
            result.rows = std::move(rows);
        } else if (!rows.empty() && !rows.front().values().empty()) {
            if (const auto* count = std::get_if<int64_t>(&rows.front().get(0))) {
                result.rows_affected = *count;
            }
        }
    }

    result.elapsed_ms = millisSince(started);
    return result;
}

Result<std::vector<catalog::TableInfo>> Database::describeTables() {
    std::lock_guard<std::mutex> lock(mutex_);
    using Out = Result<std::vector<catalog::TableInfo>>;

    auto names = catalog_->listTables();
    if (names.isErr()) {
        return Out::err(names.error());
    }
    std::vector<catalog::TableInfo> tables;
    for (const std::string& name : names.value()) {
        auto info = catalog_->getTableInfo(name);
        if (info.isErr()) {
            return Out::err(info.error());
        }
        tables.push_back(info.take());
    }
    return Out::ok(std::move(tables));
}

} // namespace db
