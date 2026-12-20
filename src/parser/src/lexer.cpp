// src/parser/src/lexer.cpp
#include "parser/lexer.h"

#include <cctype>
#include <string>
#include <utility>

namespace parser {

namespace {

bool isDigit(char c)      { return c >= '0' && c <= '9'; }
bool isIdentStart(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
bool isIdentPart(char c)  { return isIdentStart(c) || isDigit(c); }

class Lexer {
public:
    explicit Lexer(std::string_view sql) : sql_(sql) {}

    ParseResult<std::vector<Token>> run() {
        std::vector<Token> tokens;
        while (true) {
            if (auto skipped = skipTrivia(); skipped.isErr()) {
                return skipped.error();
            }
            if (atEnd()) {
                tokens.push_back(Token{TokenType::End, Keyword::Select, "", false, here()});
                return tokens;
            }
            auto token = next();
            if (token.isErr()) {
                return token.error();
            }
            tokens.push_back(token.take());
        }
    }

private:
    bool atEnd() const { return index_ >= sql_.size(); }

    // Returns '\0' past the end, which is never a valid SQL character.
    char peek(std::size_t ahead = 0) const {
        return index_ + ahead < sql_.size() ? sql_[index_ + ahead] : '\0';
    }

    SourcePos here() const { return SourcePos{line_, column_}; }

    char advance() {
        char c = sql_[index_++];
        if (c == '\n') {
            ++line_;
            column_ = 1;
        } else {
            ++column_;
        }
        return c;
    }

    static ParseError error(std::string message, SourcePos pos) {
        return ParseError{std::move(message), pos};
    }

    // Whitespace and comments.
    ParseResult<void> skipTrivia() {
        while (!atEnd()) {
            char c = peek();
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') {
                advance();
            } else if (c == '-' && peek(1) == '-') {
                while (!atEnd() && peek() != '\n') {
                    advance();
                }
            } else if (c == '/' && peek(1) == '*') {
                SourcePos start = here();
                advance();
                advance();
                while (!(peek() == '*' && peek(1) == '/')) {
                    if (atEnd()) {
                        return error("unterminated /* comment", start);
                    }
                    advance();
                }
                advance();
                advance();
            } else {
                break;
            }
        }
        return ParseResult<void>::ok();
    }

    ParseResult<Token> next() {
        SourcePos start = here();
        char      c     = peek();

        if (isIdentStart(c)) {
            return word(start);
        }
        if (isDigit(c) || (c == '.' && isDigit(peek(1)))) {
            return number(start);
        }
        if (c == '\'') {
            return quoted(start, '\'', TokenType::String, "string literal");
        }
        if (c == '"') {
            return quoted(start, '"', TokenType::Identifier, "quoted identifier");
        }
        return symbol(start);
    }

    ParseResult<Token> word(SourcePos start) {
        std::string text;
        while (isIdentPart(peek())) {
            text.push_back(advance());
        }
        if (auto keyword = lookupKeyword(text)) {
            return Token{TokenType::Keyword, *keyword, keywordName(*keyword), false, start};
        }
        return Token{TokenType::Identifier, Keyword::Select, std::move(text), false, start};
    }

    // digits [. digits] [(e|E) [+|-] digits]   or   . digits [exponent]
    ParseResult<Token> number(SourcePos start) {
        std::string text;
        bool        is_float = false;

        while (isDigit(peek())) {
            text.push_back(advance());
        }
        if (peek() == '.' && isDigit(peek(1))) {
            is_float = true;
            text.push_back(advance());
            while (isDigit(peek())) {
                text.push_back(advance());
            }
        }
        if (peek() == 'e' || peek() == 'E') {
            std::size_t sign = (peek(1) == '+' || peek(1) == '-') ? 1 : 0;
            if (!isDigit(peek(1 + sign))) {
                return error("malformed number '" + text + peek() + "': exponent has no digits",
                             start);
            }
            is_float = true;
            text.push_back(advance());
            if (sign == 1) {
                text.push_back(advance());
            }
            while (isDigit(peek())) {
                text.push_back(advance());
            }
        }
        // `12abc` is almost certainly a typo, not `12` followed by an alias.
        if (isIdentStart(peek())) {
            return error("malformed number '" + text + peek() + "'", start);
        }
        return Token{is_float ? TokenType::Float : TokenType::Integer, Keyword::Select,
                     std::move(text), false, start};
    }

    // 'text' or "name", with the delimiter doubled to embed it.
    ParseResult<Token> quoted(SourcePos start, char delimiter, TokenType type, const char* what) {
        advance(); // opening delimiter
        std::string text;
        while (true) {
            if (atEnd()) {
                return error(std::string("unterminated ") + what, start);
            }
            char c = advance();
            if (c == delimiter) {
                if (peek() == delimiter) {
                    text.push_back(advance());
                    continue;
                }
                break;
            }
            text.push_back(c);
        }
        if (type == TokenType::Identifier && text.empty()) {
            return error("empty quoted identifier", start);
        }
        return Token{type, Keyword::Select, std::move(text), type == TokenType::Identifier, start};
    }

    ParseResult<Token> symbol(SourcePos start) {
        char c = advance();
        auto make = [&](TokenType type, std::string text) {
            return Token{type, Keyword::Select, std::move(text), false, start};
        };
        switch (c) {
            case '=': return make(TokenType::Eq, "=");
            case '+': return make(TokenType::Plus, "+");
            case '-': return make(TokenType::Minus, "-");
            case '*': return make(TokenType::Star, "*");
            case '/': return make(TokenType::Slash, "/");
            case '(': return make(TokenType::LParen, "(");
            case ')': return make(TokenType::RParen, ")");
            case ',': return make(TokenType::Comma, ",");
            case '.': return make(TokenType::Dot, ".");
            case ';': return make(TokenType::Semicolon, ";");
            case '<':
                if (peek() == '=') { advance(); return make(TokenType::Le, "<="); }
                if (peek() == '>') { advance(); return make(TokenType::NotEq, "<>"); }
                return make(TokenType::Lt, "<");
            case '>':
                if (peek() == '=') { advance(); return make(TokenType::Ge, ">="); }
                return make(TokenType::Gt, ">");
            case '!':
                if (peek() == '=') { advance(); return make(TokenType::NotEq, "!="); }
                return error("unexpected character '!'", start);
            default:
                break;
        }
        if (std::isprint(static_cast<unsigned char>(c))) {
            return error(std::string("unexpected character '") + c + "'", start);
        }
        return error("unexpected non-printable or non-ASCII character outside a string", start);
    }

    std::string_view sql_;
    std::size_t      index_  = 0;
    std::size_t      line_   = 1;
    std::size_t      column_ = 1;
};

} // namespace

ParseResult<std::vector<Token>> tokenize(std::string_view sql) {
    return Lexer(sql).run();
}

} // namespace parser
