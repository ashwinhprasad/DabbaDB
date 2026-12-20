// src/parser/include/parser/lexer.h
#pragma once

#include "parser/parse_error.h"
#include "parser/token.h"

#include <string_view>
#include <vector>

namespace parser {

// Splits SQL text into tokens. The result always ends with a TokenType::End token.
//
//  - Keywords are case-insensitive. Identifiers keep the case they were written in.
//  - "double quoted" identifiers may contain anything, with "" for a literal quote,
//    and are never treated as keywords.
//  - 'single quoted' strings use '' for a literal quote and may span lines.
//  - `-- line` and `/* block */` comments are skipped.
//
// Fails with a ParseError on an unterminated string/comment, a malformed number,
// or a character that cannot start any token.
ParseResult<std::vector<Token>> tokenize(std::string_view sql);

} // namespace parser
