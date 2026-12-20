// src/parser/src/parser.cpp
#include "parser/parser.h"

#include "parser/lexer.h"
#include "parser/token.h"

#include <charconv>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace parser {

namespace {

using access_method::Column;
using access_method::ColumnType;

// Error propagation for functions returning a ParseResult<...>.
//   TRY(expr)               -- `expr` is a ParseResult<void>; return its error if any.
//   TRY_ASSIGN(decl, expr)  -- `decl = expr.take()`, or return expr's error.
#define PARSER_CONCAT_(a, b) a##b
#define PARSER_CONCAT(a, b)  PARSER_CONCAT_(a, b)
#define TRY_ASSIGN_IMPL(tmp, decl, expr) \
    auto tmp = (expr);                   \
    if (tmp.isErr()) return tmp.error(); \
    decl = tmp.take()
#define TRY_ASSIGN(decl, expr) TRY_ASSIGN_IMPL(PARSER_CONCAT(try_tmp_, __LINE__), decl, expr)
#define TRY(expr)                                          \
    do {                                                   \
        auto try_result = (expr);                          \
        if (try_result.isErr()) return try_result.error(); \
    } while (0)

std::string toUpper(std::string text) {
    for (char& c : text) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return text;
}

// Reserved for a future feature: the parser knows the word but refuses the construct.
bool isUnsupportedKeyword(Keyword keyword) {
    return keyword >= Keyword::Order || keyword == Keyword::Null;
}

std::optional<BinaryOp> comparisonOp(TokenType type) {
    switch (type) {
        case TokenType::Eq:    return BinaryOp::Eq;
        case TokenType::NotEq: return BinaryOp::Ne;
        case TokenType::Lt:    return BinaryOp::Lt;
        case TokenType::Le:    return BinaryOp::Le;
        case TokenType::Gt:    return BinaryOp::Gt;
        case TokenType::Ge:    return BinaryOp::Ge;
        default:               return std::nullopt;
    }
}

class Parser {
public:
    explicit Parser(std::vector<Token> tokens) : tokens_(std::move(tokens)) {}

    ParseResult<Statement> statement() {
        TRY_ASSIGN(Statement result, statementBody());
        const bool had_semicolon = accept(TokenType::Semicolon);
        if (!is(TokenType::End)) {
            if (had_semicolon) {
                return fail("expected end of input after ';' (only one statement is allowed)");
            }
            return unexpected("end of statement");
        }
        return result;
    }

    ParseResult<ExprRef> standaloneExpression() {
        TRY_ASSIGN(ExprRef expr, expression());
        if (!is(TokenType::End)) {
            return unexpected("end of expression");
        }
        return expr;
    }

private:
    // ----- token cursor ----------------------------------------------------

    // The End token is never consumed, so peeking past it is safe.
    const Token& peek(std::size_t ahead = 0) const {
        std::size_t index = pos_ + ahead;
        return tokens_[index < tokens_.size() ? index : tokens_.size() - 1];
    }

    const Token& advance() {
        const Token& token = tokens_[pos_];
        if (pos_ + 1 < tokens_.size()) {
            ++pos_;
        }
        return token;
    }

    bool is(TokenType type) const { return peek().type == type; }

    bool isKeyword(Keyword keyword, std::size_t ahead = 0) const {
        return peek(ahead).type == TokenType::Keyword && peek(ahead).keyword == keyword;
    }

    bool accept(TokenType type) {
        if (!is(type)) {
            return false;
        }
        advance();
        return true;
    }

    bool acceptKeyword(Keyword keyword) {
        if (!isKeyword(keyword)) {
            return false;
        }
        advance();
        return true;
    }

    // ----- errors ----------------------------------------------------------

    ParseError fail(std::string message) const { return ParseError{std::move(message), peek().pos}; }

    // "expected <what> but found <token>", or "X is not supported" when the token is a
    // reserved word whose feature does not exist yet.
    ParseError unexpected(const std::string& what) const {
        const Token& token = peek();
        if (token.type == TokenType::Keyword && isUnsupportedKeyword(token.keyword)) {
            return ParseError{std::string(keywordName(token.keyword)) + " is not supported",
                              token.pos};
        }
        return ParseError{"expected " + what + " but found " + describe(token), token.pos};
    }

    ParseResult<void> expect(TokenType type, const char* what) {
        if (!accept(type)) {
            return unexpected(what);
        }
        return ParseResult<void>::ok();
    }

    ParseResult<void> expectKeyword(Keyword keyword) {
        if (!acceptKeyword(keyword)) {
            return unexpected(std::string("'") + keywordName(keyword) + "'");
        }
        return ParseResult<void>::ok();
    }

    // A table, column or alias name: an unquoted non-reserved word, or a "quoted" one.
    ParseResult<std::string> name(const char* what) {
        const Token& token = peek();
        if (token.type == TokenType::Identifier) {
            return advance().text;
        }
        if (token.type == TokenType::Keyword) {
            return ParseError{"expected " + std::string(what) + " but found " + describe(token) +
                                  " (a reserved word; quote it to use it as a name)",
                              token.pos};
        }
        return unexpected(what);
    }

    // ----- statements ------------------------------------------------------

    ParseResult<Statement> statementBody() {
        const Token& token = peek();
        if (token.type == TokenType::Keyword) {
            switch (token.keyword) {
                case Keyword::Select: return select();
                case Keyword::Insert: return insert();
                case Keyword::Update: return update();
                case Keyword::Delete: return deleteFrom();
                case Keyword::Create: return createTable();
                case Keyword::Drop:   return dropTable();
                case Keyword::Begin:
                case Keyword::Commit:
                case Keyword::End:
                case Keyword::Rollback: {
                    auto keyword = advance().keyword;
                    acceptKeyword(Keyword::Transaction);
                    using Action = TransactionStatement::Action;
                    return Statement(TransactionStatement{keyword == Keyword::Begin ? Action::Begin :
                        keyword == Keyword::Rollback ? Action::Rollback : Action::Commit});
                }
                default:              break;
            }
        }
        return unexpected("a statement (SELECT, INSERT, UPDATE, DELETE, CREATE or DROP)");
    }

    ParseResult<Statement> select() {
        advance(); // SELECT
        SelectStatement result;
        result.distinct = acceptKeyword(Keyword::Distinct);

        do {
            TRY_ASSIGN(SelectItem item, selectItem());
            result.items.push_back(std::move(item));
        } while (accept(TokenType::Comma));

        TRY(expectKeyword(Keyword::From));
        TRY_ASSIGN(TableReference from, tableReference());
        result.from = std::move(from);

        while (true) {
            JoinClause join;
            if (accept(TokenType::Comma)) {
                join.type = JoinType::Cross;
            } else if (acceptKeyword(Keyword::Cross)) {
                TRY(expectKeyword(Keyword::Join));
                join.type = JoinType::Cross;
            } else if (isKeyword(Keyword::Inner) || isKeyword(Keyword::Join)) {
                if (acceptKeyword(Keyword::Inner)) {
                    TRY(expectKeyword(Keyword::Join));
                } else {
                    advance(); // JOIN
                }
                join.type = JoinType::Inner;
            } else {
                break;
            }

            TRY_ASSIGN(TableReference table, tableReference());
            join.table = std::move(table);
            if (join.type == JoinType::Inner) {
                TRY(expectKeyword(Keyword::On));
                TRY_ASSIGN(ExprRef condition, expression());
                join.condition = std::move(condition);
            }
            result.joins.push_back(std::move(join));
        }

        if (acceptKeyword(Keyword::Where)) {
            TRY_ASSIGN(ExprRef where, expression());
            result.where = std::move(where);
        }

        if (acceptKeyword(Keyword::Group)) {
            TRY(expectKeyword(Keyword::By));
            do {
                TRY_ASSIGN(ExprRef key, expression());
                result.group_by.push_back(std::move(key));
            } while (accept(TokenType::Comma));
        }
        if (acceptKeyword(Keyword::Having)) {
            TRY_ASSIGN(ExprRef having, expression());
            result.having = std::move(having);
        }
        return Statement(std::move(result));
    }

    ParseResult<SelectItem> selectItem() {
        SelectItem item;
        const SourcePos pos = peek().pos;

        if (accept(TokenType::Star)) {
            item.expr = std::make_unique<StarExpr>(std::nullopt, pos);
            return item;
        }
        if (is(TokenType::Identifier) && peek(1).type == TokenType::Dot &&
            peek(2).type == TokenType::Star) {
            std::string table = advance().text;
            advance(); // .
            advance(); // *
            item.expr = std::make_unique<StarExpr>(std::move(table), pos);
            return item;
        }

        TRY_ASSIGN(ExprRef expr, expression());
        item.expr = std::move(expr);
        if (acceptKeyword(Keyword::As)) {
            TRY_ASSIGN(std::string alias, name("alias"));
            item.alias = std::move(alias);
        } else if (is(TokenType::Identifier)) {
            item.alias = advance().text;
        }
        return item;
    }

    // name [[AS] alias]
    ParseResult<TableReference> tableReference() {
        TableReference table;
        table.pos = peek().pos;
        TRY_ASSIGN(std::string table_name, name("table name"));
        table.name = std::move(table_name);
        if (acceptKeyword(Keyword::As)) {
            TRY_ASSIGN(std::string alias, name("alias"));
            table.alias = std::move(alias);
        } else if (is(TokenType::Identifier)) {
            table.alias = advance().text;
        }
        return table;
    }

    ParseResult<Statement> insert() {
        advance(); // INSERT
        TRY(expectKeyword(Keyword::Into));
        InsertStatement result;
        result.table_pos = peek().pos;
        TRY_ASSIGN(std::string table, name("table name"));
        result.table = std::move(table);

        if (is(TokenType::LParen)) {
            return fail("INSERT with a column list is not supported; give a value for every "
                        "column, in table order");
        }
        if (isKeyword(Keyword::Select)) {
            return fail("INSERT ... SELECT is not supported");
        }
        TRY(expectKeyword(Keyword::Values));

        do {
            TRY(expect(TokenType::LParen, "'('"));
            std::vector<ExprRef> row;
            do {
                TRY_ASSIGN(ExprRef value, expression());
                row.push_back(std::move(value));
            } while (accept(TokenType::Comma));
            TRY(expect(TokenType::RParen, "',' or ')'"));
            result.rows.push_back(std::move(row));
        } while (accept(TokenType::Comma));

        return Statement(std::move(result));
    }

    ParseResult<Statement> update() {
        advance(); // UPDATE
        UpdateStatement result;
        result.table_pos = peek().pos;
        TRY_ASSIGN(std::string table, name("table name"));
        result.table = std::move(table);
        TRY(expectKeyword(Keyword::Set));

        do {
            Assignment assignment;
            assignment.pos = peek().pos;
            TRY_ASSIGN(std::string column, name("column name"));
            assignment.column = std::move(column);
            TRY(expect(TokenType::Eq, "'='"));
            TRY_ASSIGN(ExprRef value, expression());
            assignment.value = std::move(value);
            result.assignments.push_back(std::move(assignment));
        } while (accept(TokenType::Comma));

        if (acceptKeyword(Keyword::Where)) {
            TRY_ASSIGN(ExprRef where, expression());
            result.where = std::move(where);
        }
        return Statement(std::move(result));
    }

    ParseResult<Statement> deleteFrom() {
        advance(); // DELETE
        TRY(expectKeyword(Keyword::From));
        DeleteStatement result;
        result.table_pos = peek().pos;
        TRY_ASSIGN(std::string table, name("table name"));
        result.table = std::move(table);
        if (acceptKeyword(Keyword::Where)) {
            TRY_ASSIGN(ExprRef where, expression());
            result.where = std::move(where);
        }
        return Statement(std::move(result));
    }

    ParseResult<Statement> createTable() {
        advance(); // CREATE
        if (!isKeyword(Keyword::Table)) {
            return fail("only CREATE TABLE is supported");
        }
        advance();

        CreateTableStatement result;
        if (acceptKeyword(Keyword::If)) {
            TRY(expectKeyword(Keyword::Not));
            TRY(expectKeyword(Keyword::Exists));
            result.if_not_exists = true;
        }
        result.table_pos = peek().pos;
        TRY_ASSIGN(std::string table, name("table name"));
        result.table = std::move(table);

        TRY(expect(TokenType::LParen, "'('"));
        do {
            TRY_ASSIGN(Column column, columnDefinition());
            result.columns.push_back(std::move(column));
        } while (accept(TokenType::Comma));
        TRY(expect(TokenType::RParen, "',' or ')'"));

        return Statement(std::move(result));
    }

    // name type
    ParseResult<Column> columnDefinition() {
        Column column;
        TRY_ASSIGN(std::string column_name, name("column name"));
        column.name = std::move(column_name);
        TRY(columnType(column));

        // Anything but ',' or ')' here is most likely a constraint.
        if (!is(TokenType::Comma) && !is(TokenType::RParen) &&
            (is(TokenType::Identifier) || isKeyword(Keyword::Not) || isKeyword(Keyword::Null))) {
            return fail("column constraints (found " + describe(peek()) + ") are not supported");
        }
        return column;
    }

    // Reads the type name (and the length for CHAR/VARCHAR) into `column`.
    ParseResult<void> columnType(Column& column) {
        const Token& token = peek();
        if (token.type != TokenType::Identifier || token.quoted) {
            return unexpected("a column type");
        }
        const std::string type_name = toUpper(token.text);
        const SourcePos   type_pos  = token.pos;
        advance();

        if (type_name == "INT" || type_name == "INTEGER" || type_name == "INT32") {
            column.type = ColumnType::INT32;
        } else if (type_name == "BIGINT" || type_name == "INT64") {
            column.type = ColumnType::INT64;
        } else if (type_name == "DOUBLE" || type_name == "FLOAT" || type_name == "REAL") {
            column.type = ColumnType::DOUBLE;
        } else if (type_name == "BOOL" || type_name == "BOOLEAN") {
            column.type = ColumnType::BOOLEAN;
        } else if (type_name == "CHAR" || type_name == "VARCHAR") {
            column.type = type_name == "CHAR" ? ColumnType::CHAR : ColumnType::VARCHAR;
            return stringLength(type_name, column);
        } else {
            return ParseError{"unknown column type '" + type_name +
                                  "' (expected INT, BIGINT, DOUBLE, BOOLEAN, CHAR(n) or VARCHAR(n))",
                              type_pos};
        }

        if (is(TokenType::LParen)) {
            return fail(type_name + " does not take a length");
        }
        return ParseResult<void>::ok();
    }

    // The mandatory `(n)` after CHAR / VARCHAR.
    ParseResult<void> stringLength(const std::string& type_name, Column& column) {
        if (!is(TokenType::LParen)) {
            return fail(type_name + " requires a length, e.g. " + type_name + "(32)");
        }
        advance();

        const Token& token = peek();
        if (token.type != TokenType::Integer) {
            return unexpected("a length");
        }
        uint64_t length = 0;
        auto [end, ec]  = std::from_chars(token.text.data(), token.text.data() + token.text.size(),
                                          length);
        if (ec != std::errc() || length == 0 ||
            length > std::numeric_limits<uint32_t>::max()) {
            return fail("invalid length " + token.text + " for " + type_name +
                        ": must be between 1 and " +
                        std::to_string(std::numeric_limits<uint32_t>::max()));
        }
        advance();
        column.length = static_cast<uint32_t>(length);
        return expect(TokenType::RParen, "')'");
    }

    ParseResult<Statement> dropTable() {
        advance(); // DROP
        if (!isKeyword(Keyword::Table)) {
            return fail("only DROP TABLE is supported");
        }
        advance();

        DropTableStatement result;
        if (acceptKeyword(Keyword::If)) {
            TRY(expectKeyword(Keyword::Exists));
            result.if_exists = true;
        }
        result.table_pos = peek().pos;
        TRY_ASSIGN(std::string table, name("table name"));
        result.table = std::move(table);
        return Statement(std::move(result));
    }

    // ----- expressions -----------------------------------------------------

    // Runs `parse_fn` one nesting level deeper, failing instead of recursing past
    // MAX_NESTING_DEPTH. Applied to every construct that recurses without consuming
    // an operator chain: parentheses, NOT and unary minus.
    template <typename F>
    auto nested(F&& parse_fn) -> decltype(parse_fn()) {
        if (nesting_ >= MAX_NESTING_DEPTH) {
            return fail("expression is nested too deeply (limit " +
                        std::to_string(MAX_NESTING_DEPTH) + ")");
        }
        ++nesting_;
        auto result = parse_fn();
        --nesting_;
        return result;
    }

    // left = left <op> right, refusing a tree taller than MAX_EXPRESSION_DEPTH.
    ParseResult<void> combine(ExprRef& left, BinaryOp op, ExprRef right, SourcePos pos) {
        left = std::make_unique<BinaryExpr>(op, std::move(left), std::move(right), pos);
        if (left->depth > MAX_EXPRESSION_DEPTH) {
            return ParseError{"expression is too complex (more than " +
                                  std::to_string(MAX_EXPRESSION_DEPTH) + " levels deep)",
                              pos};
        }
        return ParseResult<void>::ok();
    }

    ParseResult<ExprRef> expression() {
        return nested([&] { return orExpression(); });
    }

    ParseResult<ExprRef> orExpression() {
        TRY_ASSIGN(ExprRef left, andExpression());
        while (isKeyword(Keyword::Or)) {
            const SourcePos pos = advance().pos;
            TRY_ASSIGN(ExprRef right, andExpression());
            TRY(combine(left, BinaryOp::Or, std::move(right), pos));
        }
        return left;
    }

    ParseResult<ExprRef> andExpression() {
        TRY_ASSIGN(ExprRef left, notExpression());
        while (isKeyword(Keyword::And)) {
            const SourcePos pos = advance().pos;
            TRY_ASSIGN(ExprRef right, notExpression());
            TRY(combine(left, BinaryOp::And, std::move(right), pos));
        }
        return left;
    }

    // NOT binds looser than comparison: `NOT a = b` is `NOT (a = b)`.
    ParseResult<ExprRef> notExpression() {
        if (!isKeyword(Keyword::Not)) {
            return comparison();
        }
        const SourcePos pos = advance().pos;
        TRY_ASSIGN(ExprRef operand, nested([&] { return notExpression(); }));
        return unary(UnaryOp::Not, std::move(operand), pos);
    }

    ParseResult<ExprRef> unary(UnaryOp op, ExprRef operand, SourcePos pos) {
        ExprRef result = std::make_unique<UnaryExpr>(op, std::move(operand), pos);
        if (result->depth > MAX_EXPRESSION_DEPTH) {
            return ParseError{"expression is too complex (more than " +
                                  std::to_string(MAX_EXPRESSION_DEPTH) + " levels deep)",
                              pos};
        }
        return result;
    }

    // Non-associative: `a < b < c` would compare a BOOLEAN to a number, which is never
    // what was meant, so it is a syntax error rather than a silent left-fold.
    ParseResult<ExprRef> comparison() {
        TRY_ASSIGN(ExprRef left, additive());
        if (auto op = comparisonOp(peek().type)) {
            const SourcePos pos = advance().pos;
            TRY_ASSIGN(ExprRef right, additive());
            TRY(combine(left, *op, std::move(right), pos));
            if (comparisonOp(peek().type)) {
                return fail("comparison operators cannot be chained; use parentheses or AND");
            }
        }
        return left;
    }

    ParseResult<ExprRef> additive() {
        TRY_ASSIGN(ExprRef left, multiplicative());
        while (is(TokenType::Plus) || is(TokenType::Minus)) {
            const Token& token = advance();
            const BinaryOp op  = token.type == TokenType::Plus ? BinaryOp::Add : BinaryOp::Sub;
            TRY_ASSIGN(ExprRef right, multiplicative());
            TRY(combine(left, op, std::move(right), token.pos));
        }
        return left;
    }

    ParseResult<ExprRef> multiplicative() {
        TRY_ASSIGN(ExprRef left, unaryMinus());
        while (is(TokenType::Star) || is(TokenType::Slash)) {
            const Token& token = advance();
            const BinaryOp op  = token.type == TokenType::Star ? BinaryOp::Mul : BinaryOp::Div;
            TRY_ASSIGN(ExprRef right, unaryMinus());
            TRY(combine(left, op, std::move(right), token.pos));
        }
        return left;
    }

    // `-5` and `-2.5` become negative literals directly, so that -9223372036854775808
    // (whose magnitude does not fit an int64) is representable. Anything else is a
    // Negate node.
    ParseResult<ExprRef> unaryMinus() {
        if (!is(TokenType::Minus)) {
            return primary();
        }
        const SourcePos pos = advance().pos;

        if (is(TokenType::Integer)) {
            return integerLiteral(advance().text, true, pos);
        }
        if (is(TokenType::Float)) {
            return floatLiteral(advance().text, true, pos);
        }
        TRY_ASSIGN(ExprRef operand, nested([&] { return unaryMinus(); }));
        return unary(UnaryOp::Negate, std::move(operand), pos);
    }

    ParseResult<ExprRef> primary() {
        const Token& token = peek();
        const SourcePos pos = token.pos;

        switch (token.type) {
            case TokenType::Integer:
                return integerLiteral(advance().text, false, pos);
            case TokenType::Float:
                return floatLiteral(advance().text, false, pos);
            case TokenType::String:
                return ExprRef(std::make_unique<LiteralExpr>(advance().text, pos));
            case TokenType::LParen: {
                advance();
                TRY_ASSIGN(ExprRef inner, expression());
                TRY(expect(TokenType::RParen, "')'"));
                return inner;
            }
            case TokenType::Identifier:
                return columnReference();
            case TokenType::Keyword:
                if (token.keyword == Keyword::True || token.keyword == Keyword::False) {
                    const bool value = token.keyword == Keyword::True;
                    advance();
                    return ExprRef(std::make_unique<LiteralExpr>(value, pos));
                }
                break;
            default:
                break;
        }
        return unexpected("an expression");
    }

    // name or table.name
    ParseResult<ExprRef> columnReference() {
        const SourcePos pos   = peek().pos;
        std::string     first = advance().text;

        if (accept(TokenType::LParen)) {
            if (accept(TokenType::Star)) {
                TRY(expect(TokenType::RParen, "')'"));
                return ExprRef(std::make_unique<CallExpr>(std::move(first), nullptr, true, pos));
            }
            TRY_ASSIGN(ExprRef arg, expression());
            TRY(expect(TokenType::RParen, "')'"));
            return ExprRef(std::make_unique<CallExpr>(std::move(first), std::move(arg), false, pos));
        }
        if (!accept(TokenType::Dot)) {
            return ExprRef(std::make_unique<ColumnRefExpr>(std::nullopt, std::move(first), pos));
        }
        TRY_ASSIGN(std::string column, name("column name"));
        return ExprRef(
            std::make_unique<ColumnRefExpr>(std::move(first), std::move(column), pos));
    }

    ParseResult<ExprRef> integerLiteral(const std::string& text, bool negative, SourcePos pos) {
        constexpr uint64_t MAGNITUDE_OF_MIN = uint64_t{1} << 63;

        uint64_t magnitude = 0;
        auto [end, ec]     = std::from_chars(text.data(), text.data() + text.size(), magnitude);
        const uint64_t limit = negative ? MAGNITUDE_OF_MIN : MAGNITUDE_OF_MIN - 1;
        if (ec != std::errc() || magnitude > limit) {
            return ParseError{"integer literal " + std::string(negative ? "-" : "") + text +
                                  " is out of range for a 64-bit integer",
                              pos};
        }
        int64_t value = negative ? static_cast<int64_t>(0 - magnitude)
                                 : static_cast<int64_t>(magnitude);
        return ExprRef(std::make_unique<LiteralExpr>(value, pos));
    }

    ParseResult<ExprRef> floatLiteral(const std::string& text, bool negative, SourcePos pos) {
        double value = 0;
        auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (ec != std::errc()) {
            return ParseError{"number " + text + " is out of range for a DOUBLE", pos};
        }
        return ExprRef(std::make_unique<LiteralExpr>(negative ? -value : value, pos));
    }

    std::vector<Token> tokens_;
    std::size_t        pos_     = 0;
    std::size_t        nesting_ = 0;
};

#undef TRY
#undef TRY_ASSIGN
#undef TRY_ASSIGN_IMPL
#undef PARSER_CONCAT
#undef PARSER_CONCAT_

} // namespace

ParseResult<Statement> parse(std::string_view sql) {
    auto tokens = tokenize(sql);
    if (tokens.isErr()) {
        return tokens.error();
    }
    if (tokens.value().size() == 1) { // just End
        return ParseError{"expected a statement but found end of input", tokens.value()[0].pos};
    }
    return Parser(tokens.take()).statement();
}

ParseResult<ExprRef> parseExpression(std::string_view sql) {
    auto tokens = tokenize(sql);
    if (tokens.isErr()) {
        return tokens.error();
    }
    return Parser(tokens.take()).standaloneExpression();
}

} // namespace parser
