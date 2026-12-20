// src/parser/src/token.cpp
#include "parser/token.h"

#include <array>
#include <cctype>
#include <utility>

namespace parser {

namespace {

constexpr std::array<std::pair<Keyword, const char*>, 46> KEYWORDS = {{
    {Keyword::Begin, "BEGIN"},
    {Keyword::Transaction, "TRANSACTION"},
    {Keyword::Commit, "COMMIT"},
    {Keyword::End, "END"},
    {Keyword::Rollback, "ROLLBACK"},
    {Keyword::Select,   "SELECT"},
    {Keyword::Distinct, "DISTINCT"},
    {Keyword::From,     "FROM"},
    {Keyword::Where,    "WHERE"},
    {Keyword::As,       "AS"},
    {Keyword::Join,     "JOIN"},
    {Keyword::Inner,    "INNER"},
    {Keyword::Cross,    "CROSS"},
    {Keyword::On,       "ON"},
    {Keyword::Insert,   "INSERT"},
    {Keyword::Into,     "INTO"},
    {Keyword::Values,   "VALUES"},
    {Keyword::Update,   "UPDATE"},
    {Keyword::Set,      "SET"},
    {Keyword::Delete,   "DELETE"},
    {Keyword::Create,   "CREATE"},
    {Keyword::Table,    "TABLE"},
    {Keyword::Drop,     "DROP"},
    {Keyword::If,       "IF"},
    {Keyword::Not,      "NOT"},
    {Keyword::Exists,   "EXISTS"},
    {Keyword::And,      "AND"},
    {Keyword::Or,       "OR"},
    {Keyword::True,     "TRUE"},
    {Keyword::False,    "FALSE"},
    {Keyword::Null,     "NULL"},
    {Keyword::Group,    "GROUP"},
    {Keyword::Order,    "ORDER"},
    {Keyword::By,       "BY"},
    {Keyword::Limit,    "LIMIT"},
    {Keyword::Offset,   "OFFSET"},
    {Keyword::Having,   "HAVING"},
    {Keyword::Left,     "LEFT"},
    {Keyword::Right,    "RIGHT"},
    {Keyword::Full,     "FULL"},
    {Keyword::Outer,    "OUTER"},
    {Keyword::Union,    "UNION"},
    {Keyword::Is,       "IS"},
    {Keyword::In,       "IN"},
    {Keyword::Like,     "LIKE"},
    {Keyword::Between,  "BETWEEN"},
}};

char upper(char c) {
    return static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
}

} // namespace

const char* keywordName(Keyword keyword) {
    for (const auto& [k, name] : KEYWORDS) {
        if (k == keyword) {
            return name;
        }
    }
    return "?"; // unreachable for a valid Keyword
}

std::optional<Keyword> lookupKeyword(std::string_view word) {
    for (const auto& [k, name] : KEYWORDS) {
        std::string_view candidate = name;
        if (candidate.size() != word.size()) {
            continue;
        }
        bool equal = true;
        for (std::size_t i = 0; i < word.size(); ++i) {
            if (upper(word[i]) != candidate[i]) {
                equal = false;
                break;
            }
        }
        if (equal) {
            return k;
        }
    }
    return std::nullopt;
}

std::string describe(const Token& token) {
    switch (token.type) {
        case TokenType::End:     return "end of input";
        case TokenType::String:  return "string literal";
        case TokenType::Integer:
        case TokenType::Float:   return "number '" + token.text + "'";
        default:                 return "'" + token.text + "'";
    }
}

} // namespace parser
