// tests/parser/lexer_test.cpp
#include <gtest/gtest.h>
#include "parser/lexer.h"

#include <string>
#include <vector>

using namespace parser;

namespace {

std::vector<Token> lex(const std::string& sql) {
    auto result = tokenize(sql);
    EXPECT_TRUE(result.isOk()) << (result.isErr() ? result.error().toString() : "");
    return result.isOk() ? result.take() : std::vector<Token>{};
}

std::string lexError(const std::string& sql) {
    auto result = tokenize(sql);
    return result.isErr() ? result.error().toString() : "OK";
}

// "type:text" per token, space-separated, without the End token.
std::string summary(const std::string& sql) {
    std::string out;
    for (const Token& t : lex(sql)) {
        if (t.type == TokenType::End) {
            break;
        }
        const char* name = "?";
        switch (t.type) {
            case TokenType::Identifier: name = "id"; break;
            case TokenType::Keyword:    name = "kw"; break;
            case TokenType::Integer:    name = "int"; break;
            case TokenType::Float:      name = "float"; break;
            case TokenType::String:     name = "str"; break;
            default:                    name = "sym"; break;
        }
        if (!out.empty()) {
            out += " ";
        }
        out += std::string(name) + ":" + t.text;
    }
    return out;
}

TEST(LexerTest, EmptyInputYieldsOnlyEnd) {
    auto tokens = lex("");
    ASSERT_EQ(tokens.size(), 1u);
    EXPECT_EQ(tokens[0].type, TokenType::End);
}

TEST(LexerTest, WhitespaceOnlyYieldsOnlyEnd) {
    auto tokens = lex(" \t\r\n  ");
    ASSERT_EQ(tokens.size(), 1u);
    EXPECT_EQ(tokens[0].type, TokenType::End);
}

TEST(LexerTest, AlwaysEndsWithEnd) {
    auto tokens = lex("SELECT 1");
    ASSERT_FALSE(tokens.empty());
    EXPECT_EQ(tokens.back().type, TokenType::End);
}

TEST(LexerTest, KeywordsAreCaseInsensitiveAndCanonicalised) {
    EXPECT_EQ(summary("select SeLeCt SELECT"), "kw:SELECT kw:SELECT kw:SELECT");
}

TEST(LexerTest, KeywordTokenCarriesItsKeyword) {
    auto tokens = lex("where");
    ASSERT_EQ(tokens[0].type, TokenType::Keyword);
    EXPECT_EQ(tokens[0].keyword, Keyword::Where);
}

TEST(LexerTest, IdentifiersKeepTheirCase) {
    EXPECT_EQ(summary("Users _tmp col_1 a1B2"), "id:Users id:_tmp id:col_1 id:a1B2");
}

TEST(LexerTest, KeywordPrefixIsStillAnIdentifier) {
    EXPECT_EQ(summary("selected fromage"), "id:selected id:fromage");
}

TEST(LexerTest, QuotedIdentifierIsNeverAKeyword) {
    auto tokens = lex("\"select\"");
    ASSERT_EQ(tokens[0].type, TokenType::Identifier);
    EXPECT_EQ(tokens[0].text, "select");
    EXPECT_TRUE(tokens[0].quoted);
}

TEST(LexerTest, QuotedIdentifierMayContainSpacesAndEscapedQuotes) {
    auto tokens = lex("\"my \"\"col\"\"\"");
    ASSERT_EQ(tokens[0].type, TokenType::Identifier);
    EXPECT_EQ(tokens[0].text, "my \"col\"");
}

TEST(LexerTest, UnquotedIdentifierIsNotMarkedQuoted) {
    EXPECT_FALSE(lex("abc")[0].quoted);
}

TEST(LexerTest, IntegerAndFloatLiterals) {
    EXPECT_EQ(summary("0 42 007"), "int:0 int:42 int:007");
    EXPECT_EQ(summary("1.5 0.25 .5"), "float:1.5 float:0.25 float:.5");
    EXPECT_EQ(summary("1e3 2E-2 1.5e+10"), "float:1e3 float:2E-2 float:1.5e+10");
}

TEST(LexerTest, MinusIsNeverPartOfANumber) {
    EXPECT_EQ(summary("-5"), "sym:- int:5");
    EXPECT_EQ(summary("1-2"), "int:1 sym:- int:2");
}

TEST(LexerTest, TrailingDotIsNotPartOfAnInteger) {
    // `t.1` style is not valid SQL anyway, but `1.` must not swallow the dot silently.
    EXPECT_EQ(summary("1."), "int:1 sym:.");
}

TEST(LexerTest, StringLiteral) {
    auto tokens = lex("'hello world'");
    ASSERT_EQ(tokens[0].type, TokenType::String);
    EXPECT_EQ(tokens[0].text, "hello world");
}

TEST(LexerTest, StringEscapedQuote) {
    EXPECT_EQ(lex("'it''s'")[0].text, "it's");
    EXPECT_EQ(lex("''''")[0].text, "'");
}

TEST(LexerTest, EmptyString) {
    auto tokens = lex("''");
    ASSERT_EQ(tokens[0].type, TokenType::String);
    EXPECT_EQ(tokens[0].text, "");
}

TEST(LexerTest, StringMayContainKeywordsAndCommentMarkers) {
    EXPECT_EQ(lex("'SELECT -- not a comment'")[0].text, "SELECT -- not a comment");
}

TEST(LexerTest, StringMayContainNonAscii) {
    EXPECT_EQ(lex("'h\xc3\xa9llo'")[0].text, "h\xc3\xa9llo");
}

TEST(LexerTest, StringMaySpanLines) {
    EXPECT_EQ(lex("'a\nb'")[0].text, "a\nb");
}

TEST(LexerTest, Operators) {
    EXPECT_EQ(summary("= <> != < <= > >="),
              "sym:= sym:<> sym:!= sym:< sym:<= sym:> sym:>=");
    EXPECT_EQ(lex("<>")[0].type, TokenType::NotEq);
    EXPECT_EQ(lex("!=")[0].type, TokenType::NotEq);
    EXPECT_EQ(lex("<=")[0].type, TokenType::Le);
    EXPECT_EQ(lex(">=")[0].type, TokenType::Ge);
}

TEST(LexerTest, OperatorsWithoutSpaces) {
    EXPECT_EQ(summary("a<=b"), "id:a sym:<= id:b");
    EXPECT_EQ(summary("a<>b"), "id:a sym:<> id:b");
    EXPECT_EQ(summary("a<b"), "id:a sym:< id:b");
}

TEST(LexerTest, Punctuation) {
    EXPECT_EQ(summary("( ) , . ; + - * /"),
              "sym:( sym:) sym:, sym:. sym:; sym:+ sym:- sym:* sym:/");
}

TEST(LexerTest, QualifiedName) {
    EXPECT_EQ(summary("t.col"), "id:t sym:. id:col");
    EXPECT_EQ(summary("t.*"), "id:t sym:. sym:*");
}

TEST(LexerTest, LineComment) {
    EXPECT_EQ(summary("a -- comment here\nb"), "id:a id:b");
    EXPECT_EQ(summary("a -- trailing comment"), "id:a");
}

TEST(LexerTest, BlockComment) {
    EXPECT_EQ(summary("a /* c1 */ b /* multi\nline */ c"), "id:a id:b id:c");
}

TEST(LexerTest, BlockCommentIsNotNested) {
    EXPECT_EQ(summary("a /* x /* y */ b"), "id:a id:b");
}

TEST(LexerTest, SlashAloneIsDivide) {
    EXPECT_EQ(summary("a / b"), "id:a sym:/ id:b");
}

TEST(LexerTest, TracksLineAndColumn) {
    auto tokens = lex("SELECT a,\n  b\nFROM t");
    ASSERT_EQ(tokens.size(), 7u); // SELECT a , b FROM t End
    EXPECT_EQ(tokens[0].pos, (SourcePos{1, 1}));  // SELECT
    EXPECT_EQ(tokens[1].pos, (SourcePos{1, 8}));  // a
    EXPECT_EQ(tokens[2].pos, (SourcePos{1, 9}));  // ,
    EXPECT_EQ(tokens[3].pos, (SourcePos{2, 3}));  // b
    EXPECT_EQ(tokens[4].pos, (SourcePos{3, 1}));  // FROM
    EXPECT_EQ(tokens[5].pos, (SourcePos{3, 6}));  // t
    EXPECT_EQ(tokens[6].pos, (SourcePos{3, 7}));  // End
}

TEST(LexerTest, PositionsAfterCommentsAndStrings) {
    auto tokens = lex("/* a\nb */ x 'p\nq' y");
    ASSERT_EQ(tokens.size(), 4u);
    EXPECT_EQ(tokens[0].pos, (SourcePos{2, 6}));
    EXPECT_EQ(tokens[1].pos, (SourcePos{2, 8}));
    EXPECT_EQ(tokens[2].pos, (SourcePos{3, 4}));
}

TEST(LexerTest, DescribeTokens) {
    auto tokens = lex("FROM 12 'x' name");
    EXPECT_EQ(describe(tokens[0]), "'FROM'");
    EXPECT_EQ(describe(tokens[1]), "number '12'");
    EXPECT_EQ(describe(tokens[2]), "string literal");
    EXPECT_EQ(describe(tokens[3]), "'name'");
    EXPECT_EQ(describe(tokens[4]), "end of input");
}

TEST(LexerTest, LookupKeyword) {
    EXPECT_EQ(lookupKeyword("select"), Keyword::Select);
    EXPECT_EQ(lookupKeyword("Order"), Keyword::Order);
    EXPECT_FALSE(lookupKeyword("selec").has_value());
    EXPECT_FALSE(lookupKeyword("selects").has_value());
    EXPECT_FALSE(lookupKeyword("").has_value());
}

TEST(LexerTest, KeywordNameRoundTrips) {
    for (Keyword k : {Keyword::Select, Keyword::Where, Keyword::Null, Keyword::Between}) {
        EXPECT_EQ(lookupKeyword(keywordName(k)), k);
    }
}

// ---- errors ---------------------------------------------------------------

TEST(LexerTest, UnterminatedString) {
    EXPECT_EQ(lexError("SELECT 'abc"), "1:8: unterminated string literal");
}

TEST(LexerTest, UnterminatedStringAfterEscapedQuote) {
    EXPECT_EQ(lexError("'abc''"), "1:1: unterminated string literal");
}

TEST(LexerTest, UnterminatedQuotedIdentifier) {
    EXPECT_EQ(lexError("a \"abc"), "1:3: unterminated quoted identifier");
}

TEST(LexerTest, EmptyQuotedIdentifier) {
    EXPECT_EQ(lexError("\"\""), "1:1: empty quoted identifier");
}

TEST(LexerTest, UnterminatedBlockComment) {
    EXPECT_EQ(lexError("a\n/* never closed"), "2:1: unterminated /* comment");
}

TEST(LexerTest, UnexpectedCharacter) {
    EXPECT_EQ(lexError("a @ b"), "1:3: unexpected character '@'");
    EXPECT_EQ(lexError("a # b"), "1:3: unexpected character '#'");
    EXPECT_EQ(lexError("a % b"), "1:3: unexpected character '%'");
    EXPECT_EQ(lexError("a ! b"), "1:3: unexpected character '!'");
}

TEST(LexerTest, NonAsciiOutsideStringIsRejected) {
    EXPECT_NE(lexError("a \xc3\xa9"), "OK");
}

TEST(LexerTest, MalformedNumbers) {
    EXPECT_EQ(lexError("12abc"), "1:1: malformed number '12a'");
    EXPECT_EQ(lexError("1e"), "1:1: malformed number '1e': exponent has no digits");
    EXPECT_EQ(lexError("1e+"), "1:1: malformed number '1e': exponent has no digits");
    EXPECT_EQ(lexError("1.5x"), "1:1: malformed number '1.5x'");
}

} // namespace
