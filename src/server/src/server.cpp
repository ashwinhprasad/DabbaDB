// src/server/src/server.cpp
#include "server/server.h"

#include "dabbadb.grpc.pb.h"

#include <grpcpp/grpcpp.h>

#include <chrono>

namespace server {

namespace pb = dabbadb::v1;
using storage::Error;
using storage::Result;

namespace {

pb::ColumnType toProto(access_method::ColumnType type) {
    using T = access_method::ColumnType;
    switch (type) {
        case T::INT32:   return pb::COLUMN_TYPE_INT32;
        case T::INT64:   return pb::COLUMN_TYPE_INT64;
        case T::DOUBLE:  return pb::COLUMN_TYPE_DOUBLE;
        case T::BOOLEAN: return pb::COLUMN_TYPE_BOOLEAN;
        case T::CHAR:    return pb::COLUMN_TYPE_CHAR;
        case T::VARCHAR: return pb::COLUMN_TYPE_VARCHAR;
    }
    return pb::COLUMN_TYPE_UNSPECIFIED;
}

pb::Stage toProto(db::Stage stage) {
    switch (stage) {
        case db::Stage::Parse:    return pb::STAGE_PARSE;
        case db::Stage::Bind:     return pb::STAGE_BIND;
        case db::Stage::Plan:     return pb::STAGE_PLAN;
        case db::Stage::Execute:  return pb::STAGE_EXECUTE;
        case db::Stage::Internal: return pb::STAGE_INTERNAL;
    }
    return pb::STAGE_UNSPECIFIED;
}

void fill(pb::Column* out, const std::string& name, access_method::ColumnType type, uint32_t length) {
    out->set_name(name);
    out->set_type(toProto(type));
    out->set_length(length);
}

void fill(pb::Value* out, const access_method::Value& value) {
    struct Visitor {
        pb::Value* out;
        void operator()(int32_t v) const { out->set_int32_value(v); }
        void operator()(int64_t v) const { out->set_int64_value(v); }
        void operator()(double v) const { out->set_double_value(v); }
        void operator()(bool v) const { out->set_bool_value(v); }
        void operator()(const std::string& v) const { out->set_string_value(v); }
    };
    std::visit(Visitor{out}, value);
}

void fill(pb::Error* out, const db::QueryError& error) {
    out->set_transaction_id(error.transaction_id);
    out->set_transaction_state(error.transaction_state);
    out->set_stage(toProto(error.stage));
    out->set_code(error.code);
    out->set_message(error.message);
    if (error.pos) {
        out->set_has_position(true);
        out->set_line(static_cast<uint32_t>(error.pos->line));
        out->set_column(static_cast<uint32_t>(error.pos->column));
    }
}

void fill(pb::Error* out, const Error& error) {
    out->set_stage(pb::STAGE_EXECUTE);
    out->set_code(db::errorCodeName(error.code));
    out->set_message(error.message);
}

void fill(pb::ResultSet* out, const db::QueryResult& result) {
    out->set_command_tag(result.command_tag);
    for (const auto& column : result.columns) {
        fill(out->add_columns(), column.name, column.type, column.length);
    }
    for (const auto& row : result.rows) {
        pb::Row* out_row = out->add_rows();
        for (const auto& value : row.values()) {
            fill(out_row->add_values(), value);
        }
    }
    out->set_total_rows(result.total_rows);
    out->set_truncated(result.truncated);
    out->set_rows_affected(result.rows_affected);
    out->set_elapsed_ms(result.elapsed_ms);
    out->set_warning(result.warning);
    out->set_transaction_id(result.transaction_id);
    out->set_transaction_state(result.transaction_state);
}

void fill(pb::TableDescription* out, const catalog::TableInfo& table) {
    out->set_name(table.table_name);
    out->set_table_id(static_cast<int64_t>(table.table_id));
    out->set_file_name(table.file_name);
    for (const auto& column : table.columns) {
        fill(out->add_columns(), column.name, column.type, column.length);
    }
}

class Service final : public pb::DabbaDB::Service {
public:
    explicit Service(db::Database& database) : database_(database) {}
    void shutdownTransactions() { database_.shutdownTransactions(); }

    grpc::Status Ping(grpc::ServerContext*, const pb::PingRequest*, pb::PingResponse* response) override {
        response->set_version(VERSION);
        return grpc::Status::OK;
    }

    grpc::Status Execute(grpc::ServerContext*, const pb::ExecuteRequest* request,
                         pb::ExecuteResponse* response) override {
        db::QueryOutcome outcome = database_.execute(request->sql(), request->transaction_id());
        if (const auto* result = std::get_if<db::QueryResult>(&outcome)) {
            fill(response->mutable_result(), *result);
        } else {
            fill(response->mutable_error(), std::get<db::QueryError>(outcome));
        }
        return grpc::Status::OK;
    }

    grpc::Status ListTables(grpc::ServerContext*, const pb::ListTablesRequest* request,
                            pb::ListTablesResponse* response) override {
        auto tables = database_.describeTables(request->transaction_id());
        if (tables.isErr()) {
            fill(response->mutable_error(), tables.error());
            return grpc::Status::OK;
        }
        pb::TablesResult* out = response->mutable_tables();
        for (const auto& table : tables.value()) {
            fill(out->add_tables(), table);
        }
        for (const auto& table : catalog::SystemCatalog::systemTables()) {
            fill(out->add_system_tables(), table);
        }
        return grpc::Status::OK;
    }

private:
    db::Database& database_;
};

constexpr auto SHUTDOWN_GRACE = std::chrono::seconds(2);

} // namespace

struct Server::Impl {
    explicit Impl(db::Database& database) : service(database) {}

    Service                       service;
    std::unique_ptr<grpc::Server> grpc_server;
    int                           port = 0;
};

Server::Server(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Server::~Server() {
    shutdown();
}

Result<std::unique_ptr<Server>> Server::start(db::Database& database, const std::string& host, int port) {
    using Out = Result<std::unique_ptr<Server>>;

    auto impl = std::make_unique<Impl>(database);

    grpc::ServerBuilder builder;
    // gRPC lets several servers share a port by default (SO_REUSEPORT); for a database
    // that would silently split clients between two processes, so a taken port must fail.
    builder.AddChannelArgument(GRPC_ARG_ALLOW_REUSEPORT, 0);
    builder.AddListeningPort(host + ":" + std::to_string(port), grpc::InsecureServerCredentials(),
                             &impl->port);
    builder.RegisterService(&impl->service);
    impl->grpc_server = builder.BuildAndStart();
    if (impl->grpc_server == nullptr || impl->port == 0) {
        return Out::err(Error::fileOpenFailed("Cannot listen on " + host + ":" + std::to_string(port)));
    }
    return Out::ok(std::unique_ptr<Server>(new Server(std::move(impl))));
}

int Server::port() const { return impl_->port; }

void Server::shutdown() {
    impl_->service.shutdownTransactions();
    impl_->grpc_server->Shutdown(std::chrono::system_clock::now() + SHUTDOWN_GRACE);
}

void Server::wait() { impl_->grpc_server->Wait(); }

} // namespace server
