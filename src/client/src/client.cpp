// src/client/src/client.cpp
#include "client/client.h"

#include "dabbadb.grpc.pb.h"

#include <grpcpp/grpcpp.h>

#include <charconv>
#include <cstdio>

namespace client {

namespace pb = dabbadb::v1;

namespace {

constexpr auto CALL_TIMEOUT = std::chrono::seconds(10);

const char* typeName(pb::ColumnType type) {
    switch (type) {
        case pb::COLUMN_TYPE_INT32:   return "INT32";
        case pb::COLUMN_TYPE_INT64:   return "INT64";
        case pb::COLUMN_TYPE_DOUBLE:  return "DOUBLE";
        case pb::COLUMN_TYPE_BOOLEAN: return "BOOLEAN";
        case pb::COLUMN_TYPE_CHAR:    return "CHAR";
        case pb::COLUMN_TYPE_VARCHAR: return "VARCHAR";
        default:                      return "UNKNOWN";
    }
}

bool isNumeric(pb::ColumnType type) {
    return type == pb::COLUMN_TYPE_INT32 || type == pb::COLUMN_TYPE_INT64 ||
           type == pb::COLUMN_TYPE_DOUBLE;
}

const char* stageText(pb::Stage stage) {
    switch (stage) {
        case pb::STAGE_PARSE:    return "parse";
        case pb::STAGE_BIND:     return "bind";
        case pb::STAGE_PLAN:     return "plan";
        case pb::STAGE_EXECUTE:  return "execute";
        case pb::STAGE_INTERNAL: return "internal";
        default:                 return "unknown";
    }
}

Column decode(const pb::Column& column) {
    return Column{column.name(), typeName(column.type()), column.length(), isNumeric(column.type())};
}

// Shortest text that reads back as the same double, always with a '.' or exponent so a
// DOUBLE 2 does not look like an INT 2.
std::string doubleText(double value) {
    char buffer[64];
    auto [end, ec] = std::to_chars(buffer, buffer + sizeof(buffer), value);
    if (ec != std::errc()) {
        return std::to_string(value);
    }
    std::string text(buffer, end);
    if (text.find_first_of(".eEn") == std::string::npos) { // 'n' covers nan and inf
        text += ".0";
    }
    return text;
}

std::string decode(const pb::Value& value) {
    switch (value.kind_case()) {
        case pb::Value::kInt32Value:  return std::to_string(value.int32_value());
        case pb::Value::kInt64Value:  return std::to_string(value.int64_value());
        case pb::Value::kDoubleValue: return doubleText(value.double_value());
        case pb::Value::kBoolValue:   return value.bool_value() ? "true" : "false";
        case pb::Value::kStringValue: return value.string_value();
        case pb::Value::KIND_NOT_SET: return "";
    }
    return "";
}

TableDescription decode(const pb::TableDescription& table) {
    TableDescription out;
    out.name      = table.name();
    out.table_id  = table.table_id();
    out.file_name = table.file_name();
    for (const auto& column : table.columns()) {
        out.columns.push_back(decode(column));
    }
    return out;
}

StatementError decode(const pb::Error& error) {
    StatementError out;
    out.transaction_id = error.transaction_id();
    out.transaction_state = error.transaction_state();
    out.stage        = stageText(error.stage());
    out.code         = error.code();
    out.message      = error.message();
    out.has_position = error.has_position();
    out.line         = error.line();
    out.column       = error.column();
    return out;
}

ResultSet decode(const pb::ResultSet& result) {
    ResultSet out;
    out.transaction_id = result.transaction_id();
    out.transaction_state = result.transaction_state();
    out.command_tag = result.command_tag();
    for (const auto& column : result.columns()) {
        out.columns.push_back(decode(column));
    }
    out.rows.reserve(result.rows_size());
    for (const auto& row : result.rows()) {
        std::vector<std::string> cells;
        cells.reserve(row.values_size());
        for (const auto& value : row.values()) {
            cells.push_back(decode(value));
        }
        out.rows.push_back(std::move(cells));
    }
    out.total_rows    = result.total_rows();
    out.truncated     = result.truncated();
    out.rows_affected = result.rows_affected();
    out.elapsed_ms    = result.elapsed_ms();
    out.warning       = result.warning();
    return out;
}

} // namespace

struct Client::Impl {
    std::string                         target;
    std::string                         server_version;
    std::unique_ptr<pb::DabbaDB::Stub>  stub;

    std::string transportError(const grpc::Status& status) const {
        switch (status.error_code()) {
            case grpc::StatusCode::UNAVAILABLE:
                return "Cannot reach the server at " + target + " (" + status.error_message() + ")";
            case grpc::StatusCode::DEADLINE_EXCEEDED:
                return "The server at " + target + " did not answer in time";
            default:
                return "RPC to " + target + " failed: " + status.error_message();
        }
    }
};

Client::Client(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Client::~Client() = default;

const std::string& Client::target() const { return impl_->target; }
const std::string& Client::serverVersion() const { return impl_->server_version; }

Reply<std::unique_ptr<Client>> Client::connect(const std::string& host, int port,
                                               std::chrono::milliseconds timeout) {
    using Out = Reply<std::unique_ptr<Client>>;

    auto impl    = std::make_unique<Impl>();
    impl->target = host + ":" + std::to_string(port);

    grpc::ChannelArguments args;
    // A result can be many rows of wide strings; the default 4 MB receive limit is too low.
    args.SetMaxReceiveMessageSize(-1);
    auto channel = grpc::CreateCustomChannel(impl->target, grpc::InsecureChannelCredentials(), args);
    if (!channel->WaitForConnected(std::chrono::system_clock::now() + timeout)) {
        return Out::err("Cannot connect to " + impl->target + ": nothing is listening there");
    }
    impl->stub = pb::DabbaDB::NewStub(channel);

    grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() + CALL_TIMEOUT);
    pb::PingRequest  request;
    pb::PingResponse response;
    grpc::Status     status = impl->stub->Ping(&context, request, &response);
    if (!status.ok()) {
        return Out::err(impl->transportError(status));
    }
    impl->server_version = response.version();
    return Out::ok(std::unique_ptr<Client>(new Client(std::move(impl))));
}

Reply<std::string> Client::ping() {
    using Out = Reply<std::string>;

    grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() + CALL_TIMEOUT);
    pb::PingRequest  request;
    pb::PingResponse response;
    grpc::Status     status = impl_->stub->Ping(&context, request, &response);
    if (!status.ok()) {
        return Out::err(impl_->transportError(status));
    }
    return Out::ok(response.version());
}

Reply<ExecuteOutcome> Client::execute(const std::string& sql, uint64_t transaction_id) {
    using Out = Reply<ExecuteOutcome>;

    grpc::ClientContext context;
    pb::ExecuteRequest  request;
    pb::ExecuteResponse response;
    request.set_sql(sql);
    request.set_transaction_id(transaction_id);
    grpc::Status status = impl_->stub->Execute(&context, request, &response);
    if (!status.ok()) {
        return Out::err(impl_->transportError(status));
    }
    switch (response.outcome_case()) {
        case pb::ExecuteResponse::kResult: return Out::ok(decode(response.result()));
        case pb::ExecuteResponse::kError:  return Out::ok(decode(response.error()));
        case pb::ExecuteResponse::OUTCOME_NOT_SET: break;
    }
    return Out::err("The server sent an empty reply");
}

Reply<std::vector<TableDescription>> Client::listTables(uint64_t transaction_id) {
    auto listing = describeCatalog(transaction_id);
    if (!listing.isOk()) {
        return Reply<std::vector<TableDescription>>::err(listing.error());
    }
    return Reply<std::vector<TableDescription>>::ok(std::move(listing.take().tables));
}

Reply<CatalogListing> Client::describeCatalog(uint64_t transaction_id) {
    using Out = Reply<CatalogListing>;

    grpc::ClientContext context;
    context.set_deadline(std::chrono::system_clock::now() + CALL_TIMEOUT);
    pb::ListTablesRequest  request;
    request.set_transaction_id(transaction_id);
    pb::ListTablesResponse response;
    grpc::Status           status = impl_->stub->ListTables(&context, request, &response);
    if (!status.ok()) {
        return Out::err(impl_->transportError(status));
    }
    if (response.outcome_case() == pb::ListTablesResponse::kError) {
        return Out::err(response.error().code() + ": " + response.error().message());
    }

    CatalogListing listing;
    for (const auto& table : response.tables().tables()) {
        listing.tables.push_back(decode(table));
    }
    for (const auto& table : response.tables().system_tables()) {
        listing.system_tables.push_back(decode(table));
    }
    return Out::ok(std::move(listing));
}

} // namespace client
