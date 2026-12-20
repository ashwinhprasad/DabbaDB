// src/parser/include/parser/token.h
#pragma once

#include "parser/parse_error.h"

#include <optional>
#include <string>
#include <string_view>

namespace parser {

enum class TokenType {
    Identifier, // name, or "quoted name"
    Keyword,
    Integer,    // digits only
    Float,      // has a fraction and/or an exponent
    String,     // 'text'
    Eq, NotEq, Lt, Le, Gt, Ge,       // = <> (or !=) < <= > >=
    Plus, Minus, Star, Slash,
    LParen, RParen, Comma, Dot, Semicolon,
    End,        // always the last token
};

// Reserved words. A reserved word cannot be used as a bare identifier; quote it
// ("order") to use it as one.
//
// The block after Null is reserved even though no statement uses it yet, so that
// `SELECT ... ORDER BY` fails with "ORDER is not supported" rather than being read
// as a column alias, and so that adding the feature later is not a breaking change.
enum class Keyword {
    Select, Distinct, From, Where, As, Join, Inner, Cross, On,
    Insert, Into, Values, Update, Set, Delete,
    Create, Table, Drop, If, Not, Exists,
    Group, By, Having,
    Begin, Transaction, Commit, End, Rollback,
    And, Or, True, False, Null,
    // Reserved, not yet supported.
    Order, Limit, Offset, Left, Right, Full, Outer, Union,
    Is, In, Like, Between,
};

struct Token {
    TokenType   type = TokenType::End;
    Keyword     keyword = Keyword::Select; // meaningful only when type == Keyword

    // Identifier: the name with any quotes removed. Keyword: the canonical upper-case
    // spelling. String: the decoded contents. Integer/Float: the literal as written.
    // Everything else: the symbol itself.
    std::string text;

    // True for an Identifier written in "double quotes". Such a name is never a
    // keyword and never a type name, whatever its spelling.
    bool quoted = false;

    SourcePos pos;
};

// Canonical upper-case spelling, e.g. "SELECT".
const char* keywordName(Keyword keyword);

// Case-insensitive lookup; nullopt if `word` is not reserved.
std::optional<Keyword> lookupKeyword(std::string_view word);

// A short phrase for error messages: "'FROM'", "end of input", "string literal".
std::string describe(const Token& token);

} // namespace parser
