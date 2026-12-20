// src/client/src/repl.cpp
#include "client/repl.h"

#include "client/render.h"
#include "client/statement_splitter.h"

#include <algorithm>
#include <cctype>
#include <ostream>
#include <sstream>

namespace client {

namespace {

constexpr const char* PROMPT          = "dabbadb> ";
constexpr const char* PROMPT_CONTINUE = "     ...> ";

std::string trim(const std::string& text) {
    std::size_t begin = 0;
    std::size_t end   = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return text.substr(begin, end - begin);
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

} // namespace

Repl::Repl(Client& client, LineSource& source, std::ostream& out, std::ostream& err)
    : client_(client), source_(source), out_(out), err_(err) {}

Repl::~Repl() {
    if (transaction_id_) (void)client_.execute("ROLLBACK", transaction_id_);
}

int Repl::run() {
    const bool interactive = source_.interactive();
    if (interactive) {
        out_ << "DabbaDB " << client_.serverVersion() << " at " << client_.target()
             << "\nType \\? for help, \\q to quit. End a statement with ';'.\n";
    }

    std::string buffer; // the statement being typed
    for (;;) {
        const bool fresh = trim(buffer).empty();
        auto       read  = source_.read(fresh ? PROMPT : PROMPT_CONTINUE);

        if (read.kind == LineSource::Read::Kind::Interrupted) {
            buffer.clear();
            out_ << "^C\n";
            continue;
        }
        if (read.kind == LineSource::Read::Kind::Eof) {
            if (interactive) {
                out_ << "\n";
                return 0;
            }
            // A piped script may leave off the last ';'.
            if (!trim(buffer).empty()) {
                return runStatement(trim(buffer)) == Step::Failed ? 1 : 0;
            }
            return 0;
        }

        if (fresh) {
            const std::string line = trim(read.text);
            if (!line.empty() && line.front() == '\\') {
                const Step step = runCommand(line);
                if (step == Step::Quit) {
                    return 0;
                }
                if (step == Step::Failed && !interactive) {
                    return 1;
                }
                continue;
            }
        }

        buffer += read.text;
        buffer += '\n';

        SplitResult split = splitStatements(buffer);
        for (const std::string& statement : split.statements) {
            source_.remember(statement);
            if (runStatement(statement) == Step::Failed && !interactive) {
                return 1;
            }
        }
        buffer = split.pending ? split.remainder : std::string();
    }
}

int Repl::runScript(const std::string& sql) {
    SplitResult split = splitStatements(sql);
    for (const std::string& statement : split.statements) {
        if (runStatement(statement) == Step::Failed) {
            return 1;
        }
    }
    if (split.pending) {
        return runStatement(trim(split.remainder)) == Step::Failed ? 1 : 0;
    }
    return 0;
}

Repl::Step Repl::runStatement(const std::string& statement) {
    auto reply = client_.execute(statement, transaction_id_);
    if (!reply.isOk()) {
        err_ << "Error: " << reply.error() << "\n";
        return Step::Failed;
    }
    ExecuteOutcome outcome = reply.take();
    std::visit([&](const auto& value) {
        transaction_id_ = value.transaction_state == "active" || value.transaction_state == "aborting"
                            ? value.transaction_id : 0;
    }, outcome);
    if (const auto* result = std::get_if<ResultSet>(&outcome)) {
        out_ << renderResult(*result);
        return Step::Ok;
    }
    err_ << renderError(std::get<StatementError>(outcome), statement);
    return Step::Failed;
}

Repl::Step Repl::runCommand(const std::string& line) {
    std::istringstream words(line);
    std::string        command;
    words >> command;
    std::string argument;
    words >> argument;
    command = lower(command);

    if (command == "\\q" || command == "\\quit") {
        return Step::Quit;
    }
    if (command == "\\?" || command == "\\help") {
        printHelp();
        return Step::Ok;
    }
    if (command == "\\dt") {
        auto tables = client_.listTables(transaction_id_);
        if (!tables.isOk()) {
            err_ << "Error: " << tables.error() << "\n";
            return Step::Failed;
        }
        out_ << renderTableList(tables.value());
        return Step::Ok;
    }
    if (command == "\\d") {
        if (argument.empty()) {
            err_ << "Usage: \\d TABLE\n";
            return Step::Failed;
        }
        auto tables = client_.listTables(transaction_id_);
        if (!tables.isOk()) {
            err_ << "Error: " << tables.error() << "\n";
            return Step::Failed;
        }
        for (const auto& table : tables.value()) {
            if (table.name == argument) {
                out_ << renderTableDescription(table);
                return Step::Ok;
            }
        }
        err_ << "No table named \"" << argument << "\".\n";
        return Step::Failed;
    }

    err_ << "Unknown command " << command << ". Type \\? for help.\n";
    return Step::Failed;
}

void Repl::printHelp() {
    out_ << "Statements end with ';' and may span several lines.\n"
            "BEGIN TRANSACTION starts a transaction; END TRANSACTION/COMMIT commits; ROLLBACK aborts.\n"
            "\n"
            "  \\dt        list tables\n"
            "  \\d TABLE   describe a table\n"
            "  \\?         this help\n"
            "  \\q         quit (so does Ctrl-D)\n"
            "\n"
            "Ctrl-C abandons the statement you are typing.\n";
}

} // namespace client
