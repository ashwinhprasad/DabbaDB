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
        const char* operator()(const parser::TransactionStatement& s) const {
            using Action = parser::TransactionStatement::Action;
            return s.action == Action::Begin ? "BEGIN" : s.action == Action::Commit ? "COMMIT" : "ROLLBACK";
        }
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
    shutdownTransactions();
    if (bpm_ != nullptr) {
        (void)bpm_->flushAll();
    }
    deadlocks_.reset();
    transactions_.reset();
    heaps_.reset();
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
    transactions_ = std::make_unique<transaction::TransactionManager>(locks_, temp_dir,
        options_.lock_timeout, options_.undo_memory_threshold);
    deadlocks_ = std::make_unique<transaction::DeadlockDetector>(locks_, *transactions_);
    deadlocks_->start();

    return bpm_->flushAll();
}

QueryOutcome Database::execute(std::string_view sql, transaction::TransactionId transaction_id) {
    using transaction::State;
    using Action = parser::TransactionStatement::Action;
    auto parsed = parser::parse(sql);
    const auto* control = parsed.isOk() ? std::get_if<parser::TransactionStatement>(&parsed.value()) : nullptr;
    std::shared_ptr<transaction::Transaction> txn;
    {
        std::lock_guard admission(mutex_);
        if (shutting_down_) return makeError(Stage::Execute, "DatabaseClosed", "Database is shutting down");
        if (transaction_id) {
            txn = transactions_->find(transaction_id);
            if (!txn) {
                auto error = makeError(Stage::Execute, "InvalidTransaction", "Unknown or completed transaction id");
                error.transaction_id = transaction_id;
                error.transaction_state = "closed";
                return error;
            }
        } else {
            if (control && control->action != Action::Begin)
                return makeError(Stage::Execute, "NoTransaction", "Transaction id is required");
            txn = transactions_->begin();
        }
    }
    if (control && control->action == Action::Rollback) transactions_->cancel(*txn);
    std::unique_lock execution(txn->execution);
    auto attach = [&](QueryOutcome outcome) {
        std::visit([&](auto& value) {
            value.transaction_id = txn->id;
            value.transaction_state = transaction::stateName(txn->state);
        }, outcome);
        return outcome;
    };
    auto fail = [&](QueryError error) -> QueryOutcome {
        if (txn->state == State::Active || txn->state == State::Aborting || txn->state == State::Committing) {
            auto undone = rollback(*txn);
            if (undone.isErr()) {
                error.code = "RollbackFailed";
                error.message += "; rollback failed: " + undone.error().message;
            }
        }
        return attach(std::move(error));
    };
    try {
        if (control && control->action == Action::Rollback) {
            if (txn->state != State::Aborted) {
                auto undone = rollback(*txn);
                if (undone.isErr()) return attach(makeError(Stage::Execute, "RollbackFailed", undone.error().message));
            }
            QueryResult result;
            result.command_tag = "ROLLBACK";
            return attach(result);
        }
        if (txn->state != State::Active || txn->cancelled)
            return fail(makeError(Stage::Execute, "TransactionAborted", "Transaction is not active"));
        if (parsed.isErr()) return fail(makeError(Stage::Parse, "ParseError", parsed.error().message, parsed.error().pos));
        if (control && control->action == Action::Begin) {
            if (transaction_id) return fail(makeError(Stage::Execute, "NestedTransaction", "Nested transactions are not supported"));
            QueryResult result;
            result.command_tag = "BEGIN";
            return attach(result);
        }
        QueryOutcome outcome;
        if (control) {
            QueryResult result;
            result.command_tag = "COMMIT";
            outcome = result;
        } else {
            ++txn->statement;
            outcome = run(parsed.value(), *txn);
        }
        if (auto* error = std::get_if<QueryError>(&outcome)) return fail(*error);
        if (txn->cancelled) return fail(makeError(Stage::Execute, "TransactionAborted", "Transaction cancelled"));
        if (!transaction_id || control) {
            txn->state = State::Committing;
            if (txn->undo.size()) {
                auto flushed = bpm_->flushAll();
                if (flushed.isErr()) return fail(makeError(Stage::Execute, errorCodeName(flushed.error().code), flushed.error().message));
            }
            transactions_->commit(*txn);
        }
        return attach(std::move(outcome));
    } catch (const std::exception& e) {
        return fail(makeError(Stage::Internal, "Internal", e.what()));
    } catch (...) {
        return fail(makeError(Stage::Internal, "Internal", "unknown exception"));
    }
}

Result<void> Database::rollback(transaction::Transaction& txn) {
    auto result = transactions_->abort(txn, [&](const transaction::UndoRecord& record) {
        return access_method::TableHeap::applyUndo(*bpm_, record);
    });
    if (result.isErr()) return result;
    return bpm_->flushAll();
}

void Database::shutdownTransactions() {
    if (!transactions_) return;
    std::vector<std::shared_ptr<transaction::Transaction>> sessions;
    {
        std::lock_guard admission(mutex_);
        shutting_down_ = true;
        sessions = transactions_->active();
        for (const auto& txn : sessions) transactions_->cancel(*txn);
    }
    deadlocks_->stop();
    for (const auto& txn : sessions) {
        std::lock_guard execution(txn->execution);
        if (txn->state != transaction::State::Committed && txn->state != transaction::State::Aborted)
            (void)rollback(*txn);
    }
}

QueryOutcome Database::run(const parser::Statement& statement, transaction::Transaction& txn) {
    const auto started = std::chrono::steady_clock::now();
    const bool is_select               = std::holds_alternative<parser::SelectStatement>(statement);
    auto catalog_lock = txn.lock(transaction::Resource::catalog(),
        std::holds_alternative<parser::CreateTableStatement>(statement) ? transaction::LockMode::X : transaction::LockMode::S);
    if (catalog_lock.isErr()) return makeError(Stage::Execute, errorCodeName(catalog_lock.error().code), catalog_lock.error().message);

    planner::SystemCatalogReader reader(*catalog_, &txn);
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
        execution::ExecutionContext context(*bpm_, *catalog_,
            options_.data_dir / TEMP_DIR_NAME / ("query_" + std::to_string(txn.id) + "_" + std::to_string(txn.statement)),
            &txn, heaps_);
        execution::ExecutionEngine engine(&context);
        auto                       run = engine.execute(root.get());

        if (run.isErr()) {
            return makeError(Stage::Execute, errorCodeName(run.error().code), run.error().message);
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

Result<std::vector<catalog::TableInfo>> Database::describeTables(transaction::TransactionId transaction_id) {
    using Out = Result<std::vector<catalog::TableInfo>>;
    std::shared_ptr<transaction::Transaction> txn;
    {
        std::lock_guard admission(mutex_);
        if (shutting_down_) return Out::err(Error::transactionAborted("Database is shutting down"));
        txn = transaction_id ? transactions_->find(transaction_id) : transactions_->begin();
    }
    if (!txn) return Out::err(Error::transactionAborted("Unknown transaction id"));
    std::lock_guard execution(txn->execution);
    auto failure = [&](const Error& error) {
        (void)rollback(*txn);
        return Out::err(error);
    };
    auto names = catalog_->listTables(txn.get());
    if (names.isErr()) {
        return failure(names.error());
    }
    std::vector<catalog::TableInfo> tables;
    for (const std::string& name : names.value()) {
        auto info = catalog_->getTableInfo(name, txn.get());
        if (info.isErr()) {
            return failure(info.error());
        }
        tables.push_back(info.take());
    }
    if (!transaction_id) transactions_->commit(*txn);
    return Out::ok(std::move(tables));
}

} // namespace db
