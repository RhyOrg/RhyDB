#include "rhydb/query_engine/rhyql/lexer.h"

#include <string_view>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "rhydb/query_engine/rhyql/parse_exception.h"

using rhydb::query_engine::rhyql::isKeyword;
using rhydb::query_engine::rhyql::isPlainIdentifier;
using rhydb::query_engine::rhyql::Lexer;
using rhydb::query_engine::rhyql::ParseException;
using rhydb::query_engine::rhyql::TokenType;

TEST(RhyQlLexer, tokenizesEmptyInput) {
   Lexer lexer("");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 1);
   EXPECT_EQ(tokens[0].type, TokenType::END_OF_FILE);
}

TEST(RhyQlLexer, tokenizesIdentifier) {
   Lexer lexer("country");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[0].getStringValue(), "country");
   EXPECT_EQ(tokens[1].type, TokenType::END_OF_FILE);
}

TEST(RhyQlLexer, tokenizesStringLiteral) {
   Lexer lexer("'hello world'");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::STRING_LITERAL);
   EXPECT_EQ(tokens[0].getStringValue(), "hello world");
}

TEST(RhyQlLexer, tokenizesIntLiteral) {
   Lexer lexer("42");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::INT_LITERAL);
   EXPECT_EQ(tokens[0].getIntValue(), 42);
}

TEST(RhyQlLexer, invalidIntLiteral) {
   EXPECT_THAT(
      []() {
         const std::string input = fmt::format("{}0", UINT64_MAX);
         Lexer lexer(input);
         auto tokens = lexer.tokenizeAll();
      },
      ThrowsMessage<ParseException>(
         ::testing::HasSubstr("Parse error at 1:1: Invalid integer literal")
      )
   );
}

TEST(RhyQlLexer, tokenizesFloatLiteral) {
   Lexer lexer("3.14");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::FLOAT_LITERAL);
   EXPECT_DOUBLE_EQ(tokens[0].getFloatValue(), 3.14);
}

TEST(RhyQlLexer, tokenizesFloatLiteralsInScientificNotation) {
   Lexer lexer("9.0E-4 1e5 2.5e+3 1E-10");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 5);
   EXPECT_EQ(tokens[0].type, TokenType::FLOAT_LITERAL);
   EXPECT_DOUBLE_EQ(tokens[0].getFloatValue(), 0.0009);
   EXPECT_EQ(tokens[1].type, TokenType::FLOAT_LITERAL);
   EXPECT_DOUBLE_EQ(tokens[1].getFloatValue(), 100000.0);
   EXPECT_EQ(tokens[2].type, TokenType::FLOAT_LITERAL);
   EXPECT_DOUBLE_EQ(tokens[2].getFloatValue(), 2500.0);
   EXPECT_EQ(tokens[3].type, TokenType::FLOAT_LITERAL);
   EXPECT_DOUBLE_EQ(tokens[3].getFloatValue(), 1e-10);
}

TEST(RhyQlLexer, scientificNotationDoesNotSwallowSubtraction) {
   Lexer lexer("2-1");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 4);
   EXPECT_EQ(tokens[0].type, TokenType::INT_LITERAL);
   EXPECT_EQ(tokens[1].type, TokenType::MINUS);
   EXPECT_EQ(tokens[2].type, TokenType::INT_LITERAL);
}

TEST(RhyQlLexer, invalidFloatLiteralWithIncompleteExponent) {
   EXPECT_THAT(
      []() {
         Lexer lexer("1.5e-");
         auto tokens = lexer.tokenizeAll();
      },
      ThrowsMessage<ParseException>(
         ::testing::HasSubstr("Parse error at 1:1: Invalid float literal")
      )
   );
}

TEST(RhyQlLexer, invalidFloatLiteral) {
   EXPECT_THAT(
      []() {
         Lexer lexer("1.2.3");
         auto tokens = lexer.tokenizeAll();
      },
      ThrowsMessage<ParseException>(
         ::testing::HasSubstr("Parse error at 1:1: Invalid float literal")
      )
   );
}

TEST(RhyQlLexer, tokenizesBoolLiterals) {
   Lexer lexer("true false");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 3);
   EXPECT_EQ(tokens[0].type, TokenType::BOOL_LITERAL);
   EXPECT_TRUE(tokens[0].getBoolValue());
   EXPECT_EQ(tokens[1].type, TokenType::BOOL_LITERAL);
   EXPECT_FALSE(tokens[1].getBoolValue());
}

TEST(RhyQlLexer, tokenizesNullLiteral) {
   Lexer lexer("null");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::NULL_LITERAL);
}

TEST(RhyQlLexer, tokenizesLetKeyword) {
   Lexer lexer("let");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::LET);
}

TEST(RhyQlLexer, keywordsAreCaseSensitiveAndWholeWords) {
   Lexer lexer("True NULL lets _let null_");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 6);
   for (size_t i = 0; i < 5; ++i) {
      EXPECT_EQ(tokens[i].type, TokenType::IDENTIFIER);
   }
   EXPECT_EQ(tokens[2].getStringValue(), "lets");
}

TEST(RhyQlLexer, isKeyword) {
   EXPECT_TRUE(isKeyword("true"));
   EXPECT_TRUE(isKeyword("false"));
   EXPECT_TRUE(isKeyword("null"));
   EXPECT_TRUE(isKeyword("let"));
   EXPECT_FALSE(isKeyword(""));
   EXPECT_FALSE(isKeyword("TRUE"));
   EXPECT_FALSE(isKeyword("lets"));
   EXPECT_FALSE(isKeyword("country"));
   // Parameter types of definitions are ordinary identifiers.
   EXPECT_FALSE(isKeyword("scalar"));
   EXPECT_FALSE(isKeyword("table"));
}

TEST(RhyQlLexer, isPlainIdentifier) {
   EXPECT_TRUE(isPlainIdentifier("country"));
   EXPECT_TRUE(isPlainIdentifier("_x1"));
   EXPECT_TRUE(isPlainIdentifier("_"));
   EXPECT_TRUE(isPlainIdentifier("Lineage_2"));
   EXPECT_TRUE(isPlainIdentifier("TRUE"));
   EXPECT_FALSE(isPlainIdentifier(""));
   EXPECT_FALSE(isPlainIdentifier("true"));
   EXPECT_FALSE(isPlainIdentifier("false"));
   EXPECT_FALSE(isPlainIdentifier("null"));
   EXPECT_FALSE(isPlainIdentifier("let"));
   EXPECT_FALSE(isPlainIdentifier("1x"));
   EXPECT_FALSE(isPlainIdentifier("a-b"));
   EXPECT_FALSE(isPlainIdentifier("a b"));
   EXPECT_FALSE(isPlainIdentifier("a.b"));
   EXPECT_FALSE(isPlainIdentifier("\xC3\xA4"));
   EXPECT_FALSE(isPlainIdentifier("a\xC3\xA4"));
}

TEST(RhyQlLexer, isPlainIdentifierAgreesWithTheLexer) {
   for (const std::string_view name :
        {"country", "_x1", "TRUE", "true", "false", "null", "let", "1x", "a-b", "a.b"}) {
      Lexer lexer(name);
      bool lexed_as_one_identifier = false;
      try {
         auto tokens = lexer.tokenizeAll();
         lexed_as_one_identifier = tokens.size() == 2 && tokens[0].type == TokenType::IDENTIFIER &&
                                   tokens[0].getStringValue() == name;
      } catch (const ParseException&) {
         lexed_as_one_identifier = false;
      }
      EXPECT_EQ(isPlainIdentifier(name), lexed_as_one_identifier) << name;
   }
}

TEST(RhyQlLexer, tokenizesOperators) {
   Lexer lexer("= <> < > <= >= && || ! -");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 11);
   EXPECT_EQ(tokens[0].type, TokenType::EQUALS);
   EXPECT_EQ(tokens[1].type, TokenType::NOT_EQUALS);
   EXPECT_EQ(tokens[2].type, TokenType::LESS_THAN);
   EXPECT_EQ(tokens[3].type, TokenType::GREATER_THAN);
   EXPECT_EQ(tokens[4].type, TokenType::LESS_EQUAL);
   EXPECT_EQ(tokens[5].type, TokenType::GREATER_EQUAL);
   EXPECT_EQ(tokens[6].type, TokenType::AND);
   EXPECT_EQ(tokens[7].type, TokenType::OR);
   EXPECT_EQ(tokens[8].type, TokenType::NOT);
   EXPECT_EQ(tokens[9].type, TokenType::MINUS);
}

TEST(RhyQlLexer, invalidPartialAnd) {
   EXPECT_THAT(
      []() {
         Lexer lexer("a & b");
         auto tokens = lexer.tokenizeAll();
      },
      ThrowsMessage<ParseException>(::testing::HasSubstr("Parse error at 1:3: Expected '&&'"))
   );
}

TEST(RhyQlLexer, invalidPartialOr) {
   EXPECT_THAT(
      []() {
         Lexer lexer("a | b");
         auto tokens = lexer.tokenizeAll();
      },
      ThrowsMessage<ParseException>(::testing::HasSubstr("Parse error at 1:3: Expected '||'"))
   );
}

TEST(RhyQlLexer, invalidPartialColon) {
   EXPECT_THAT(
      []() {
         Lexer lexer("a : b");
         auto tokens = lexer.tokenizeAll();
      },
      ThrowsMessage<ParseException>(
         ::testing::HasSubstr("Parse error at 1:3: Expected '::' or ':='")
      )
   );
}

TEST(RhyQlLexer, tokenizesPunctuation) {
   Lexer lexer(". , ( ) { } :: :=");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 9);
   EXPECT_EQ(tokens[0].type, TokenType::DOT);
   EXPECT_EQ(tokens[1].type, TokenType::COMMA);
   EXPECT_EQ(tokens[2].type, TokenType::LEFT_PAREN);
   EXPECT_EQ(tokens[3].type, TokenType::RIGHT_PAREN);
   EXPECT_EQ(tokens[4].type, TokenType::LEFT_BRACE);
   EXPECT_EQ(tokens[5].type, TokenType::RIGHT_BRACE);
   EXPECT_EQ(tokens[6].type, TokenType::DOUBLE_COLON);
   EXPECT_EQ(tokens[7].type, TokenType::COLON_EQUALS);
}

TEST(RhyQlLexer, tokenizesBrackets) {
   Lexer lexer("[ ]");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 3);
   EXPECT_EQ(tokens[0].type, TokenType::LEFT_BRACKET);
   EXPECT_EQ(tokens[1].type, TokenType::RIGHT_BRACKET);
   EXPECT_EQ(tokens[2].type, TokenType::END_OF_FILE);
}

TEST(RhyQlLexer, tokenizesBracketIndexing) {
   Lexer lexer("a[3]");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 5);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[0].getStringValue(), "a");
   EXPECT_EQ(tokens[1].type, TokenType::LEFT_BRACKET);
   EXPECT_EQ(tokens[2].type, TokenType::INT_LITERAL);
   EXPECT_EQ(tokens[2].getIntValue(), 3);
   EXPECT_EQ(tokens[3].type, TokenType::RIGHT_BRACKET);
   EXPECT_EQ(tokens[4].type, TokenType::END_OF_FILE);
}

TEST(RhyQlLexer, tokenizesMethodCallChain) {
   Lexer lexer("data.filter(country = 'USA').group(by:={}, aggs:={count:=count()})");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 27);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[0].getStringValue(), "data");
   EXPECT_EQ(tokens[1].type, TokenType::DOT);
   EXPECT_EQ(tokens[2].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[2].getStringValue(), "filter");
   EXPECT_EQ(tokens[3].type, TokenType::LEFT_PAREN);
   EXPECT_EQ(tokens[4].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[4].getStringValue(), "country");
   EXPECT_EQ(tokens[5].type, TokenType::EQUALS);
   EXPECT_EQ(tokens[6].type, TokenType::STRING_LITERAL);
   EXPECT_EQ(tokens[6].getStringValue(), "USA");
   EXPECT_EQ(tokens[7].type, TokenType::RIGHT_PAREN);
   EXPECT_EQ(tokens[8].type, TokenType::DOT);
   EXPECT_EQ(tokens[9].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[9].getStringValue(), "group");
   EXPECT_EQ(tokens[10].type, TokenType::LEFT_PAREN);
   EXPECT_EQ(tokens[11].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[11].getStringValue(), "by");
   EXPECT_EQ(tokens[12].type, TokenType::COLON_EQUALS);
   EXPECT_EQ(tokens[13].type, TokenType::LEFT_BRACE);
   EXPECT_EQ(tokens[14].type, TokenType::RIGHT_BRACE);
   EXPECT_EQ(tokens[15].type, TokenType::COMMA);
   EXPECT_EQ(tokens[16].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[16].getStringValue(), "aggs");
   EXPECT_EQ(tokens[17].type, TokenType::COLON_EQUALS);
   EXPECT_EQ(tokens[18].type, TokenType::LEFT_BRACE);
   EXPECT_EQ(tokens[19].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[20].type, TokenType::COLON_EQUALS);
   EXPECT_EQ(tokens[21].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[22].type, TokenType::LEFT_PAREN);
   EXPECT_EQ(tokens[23].type, TokenType::RIGHT_PAREN);
   EXPECT_EQ(tokens[24].type, TokenType::RIGHT_BRACE);
   EXPECT_EQ(tokens[25].type, TokenType::RIGHT_PAREN);
   EXPECT_EQ(tokens[26].type, TokenType::END_OF_FILE);
}

TEST(RhyQlLexer, tokenizesNamedParameters) {
   Lexer lexer("hasMutation(position:=1000, sequenceName:='segment1')");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 11);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[1].type, TokenType::LEFT_PAREN);
   EXPECT_EQ(tokens[2].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[2].getStringValue(), "position");
   EXPECT_EQ(tokens[3].type, TokenType::COLON_EQUALS);
   EXPECT_EQ(tokens[4].type, TokenType::INT_LITERAL);
   EXPECT_EQ(tokens[5].type, TokenType::COMMA);
   EXPECT_EQ(tokens[6].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[7].type, TokenType::COLON_EQUALS);
   EXPECT_EQ(tokens[8].type, TokenType::STRING_LITERAL);
   EXPECT_EQ(tokens[9].type, TokenType::RIGHT_PAREN);
}

TEST(RhyQlLexer, tokenizesTypeCast) {
   Lexer lexer("'2020-01-01'::date");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 4);
   EXPECT_EQ(tokens[0].type, TokenType::STRING_LITERAL);
   EXPECT_EQ(tokens[1].type, TokenType::DOUBLE_COLON);
   EXPECT_EQ(tokens[2].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[2].getStringValue(), "date");
}

TEST(RhyQlLexer, skipsWhitespaceAndNewlines) {
   Lexer lexer("  metadata\n  .filter(\n    country = 'USA'\n  )");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 9);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[1].type, TokenType::DOT);
}

TEST(RhyQlLexer, skipsVerticalTabAndFormFeed) {
   Lexer lexer("a\vb\fc");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 4);
   EXPECT_EQ(tokens[0].getStringValue(), "a");
   EXPECT_EQ(tokens[1].getStringValue(), "b");
   EXPECT_EQ(tokens[2].getStringValue(), "c");
}

TEST(RhyQlLexer, tracksLineAndColumn) {
   Lexer lexer("a\nb");
   auto tokens = lexer.tokenizeAll();
   EXPECT_EQ(tokens[0].location.line, 1);
   EXPECT_EQ(tokens[0].location.column, 1);
   EXPECT_EQ(tokens[1].location.line, 2);
   EXPECT_EQ(tokens[1].location.column, 1);
}

TEST(RhyQlLexer, throwsOnUnterminatedString) {
   EXPECT_THAT(
      []() {
         Lexer lexer("'unterminated");
         (void)lexer.nextToken();
      },
      ThrowsMessage<ParseException>(
         ::testing::HasSubstr("Parse error at 1:1: Unterminated string literal")
      )
   );
}

TEST(RhyQlLexer, throwsOnInvalidCharacter) {
   EXPECT_THAT(
      []() {
         Lexer lexer("@");
         (void)lexer.nextToken();
      },
      ThrowsMessage<ParseException>(
         ::testing::HasSubstr("Parse error at 1:1: Unexpected character '@'")
      )
   );
}

TEST(RhyQlLexer, skipsLineComments) {
   Lexer lexer("a -- this is a comment\nb");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 3);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[0].getStringValue(), "a");
   EXPECT_EQ(tokens[1].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[1].getStringValue(), "b");
}

TEST(RhyQlLexer, tokenizesSetLiteral) {
   Lexer lexer("{'USA', 'Germany', 'France'}");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 8);
   EXPECT_EQ(tokens[0].type, TokenType::LEFT_BRACE);
   EXPECT_EQ(tokens[1].type, TokenType::STRING_LITERAL);
   EXPECT_EQ(tokens[1].getStringValue(), "USA");
   EXPECT_EQ(tokens[2].type, TokenType::COMMA);
   EXPECT_EQ(tokens[3].type, TokenType::STRING_LITERAL);
   EXPECT_EQ(tokens[4].type, TokenType::COMMA);
   EXPECT_EQ(tokens[5].type, TokenType::STRING_LITERAL);
   EXPECT_EQ(tokens[6].type, TokenType::RIGHT_BRACE);
}

TEST(RhyQlLexer, handlesEscapedDoubleQuotesInStrings) {
   Lexer lexer("'it''s'");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::STRING_LITERAL);
   EXPECT_EQ(tokens[0].getStringValue(), "it's");
}

TEST(RhyQlLexer, handlesEscapedDoubleQuotesInStringsAtEnd) {
   Lexer lexer("'it'''");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::STRING_LITERAL);
   EXPECT_EQ(tokens[0].getStringValue(), "it'");
}

TEST(RhyQlLexer, tokenizesQuotedIdentifier) {
   Lexer lexer(R"("my column")");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[0].getStringValue(), "my column");
}

TEST(RhyQlLexer, quotedIdentifierWithEscapedDoubleQuote) {
   Lexer lexer(R"("say ""hello""")");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[0].getStringValue(), R"(say "hello")");
}

TEST(RhyQlLexer, throwsOnUnterminatedQuotedIdentifier) {
   EXPECT_THAT(
      []() {
         Lexer lexer(R"("unterminated)");
         (void)lexer.nextToken();
      },
      ThrowsMessage<ParseException>(
         ::testing::HasSubstr("Parse error at 1:1: Unterminated quoted identifier")
      )
   );
}

TEST(RhyQlLexer, quotedIdentifierWithNumericName) {
   Lexer lexer(R"("2")");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[0].getStringValue(), "2");
}

TEST(RhyQlLexer, tokenizesMinusInt) {
   Lexer lexer("-42");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 3);
   EXPECT_EQ(tokens[0].type, TokenType::MINUS);
   EXPECT_EQ(tokens[1].type, TokenType::INT_LITERAL);
   EXPECT_EQ(tokens[1].getIntValue(), 42);
}

TEST(RhyQlLexer, tokenizesMinusFloat) {
   Lexer lexer("-3.14");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 3);
   EXPECT_EQ(tokens[0].type, TokenType::MINUS);
   EXPECT_EQ(tokens[1].type, TokenType::FLOAT_LITERAL);
   EXPECT_DOUBLE_EQ(tokens[1].getFloatValue(), 3.14);
}

TEST(RhyQlLexer, disambiguatesMinusFromNegative) {
   Lexer lexer("x -42");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 4);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[0].getStringValue(), "x");
   EXPECT_EQ(tokens[1].type, TokenType::MINUS);
   EXPECT_EQ(tokens[2].type, TokenType::INT_LITERAL);
   EXPECT_EQ(tokens[2].getIntValue(), 42);
}

TEST(RhyQlLexer, tokenizesEmptyStringLiteral) {
   Lexer lexer("''");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::STRING_LITERAL);
   EXPECT_EQ(tokens[0].getStringValue(), "");
}

TEST(RhyQlLexer, tokenizesIdentifierWithUnderscores) {
   Lexer lexer("some_column");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[0].getStringValue(), "some_column");
}

TEST(RhyQlLexer, tokenizesIdentifierStartingWithUnderscore) {
   Lexer lexer("_private");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[0].getStringValue(), "_private");
}

TEST(RhyQlLexer, leadingDotIsNotAFloat) {
   // .5 is not a float literal — '.' is a DOT token, '5' is an int
   Lexer lexer(".5");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 3);
   EXPECT_EQ(tokens[0].type, TokenType::DOT);
   EXPECT_EQ(tokens[1].type, TokenType::INT_LITERAL);
   EXPECT_EQ(tokens[1].getIntValue(), 5);
}

TEST(RhyQlLexer, trailingDotIsAFloat) {
   // 5. has a dot so is_float=true; fast_float parses "5." as 5.0
   Lexer lexer("5.");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::FLOAT_LITERAL);
   EXPECT_DOUBLE_EQ(tokens[0].getFloatValue(), 5.0);
}

TEST(RhyQlLexer, skipsCommentAtEndOfInputWithNoNewline) {
   Lexer lexer("a -- comment");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[0].getStringValue(), "a");
   EXPECT_EQ(tokens[1].type, TokenType::END_OF_FILE);
}

TEST(RhyQlLexer, skipsTabs) {
   Lexer lexer("a\tb");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 3);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[0].getStringValue(), "a");
   EXPECT_EQ(tokens[1].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[1].getStringValue(), "b");
}

TEST(RhyQlLexer, handlesCRLFLineEndings) {
   Lexer lexer("a\r\nb");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 3);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[0].location.line, 1);
   EXPECT_EQ(tokens[1].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[1].location.line, 2);
}

TEST(RhyQlLexer, partialAndAtEofThrows) {
   EXPECT_THAT(
      []() {
         Lexer lexer("&");
         (void)lexer.nextToken();
      },
      ThrowsMessage<ParseException>(::testing::HasSubstr("Parse error at 1:1: Expected '&&'"))
   );
}

TEST(RhyQlLexer, partialOrAtEofThrows) {
   EXPECT_THAT(
      []() {
         Lexer lexer("|");
         (void)lexer.nextToken();
      },
      ThrowsMessage<ParseException>(::testing::HasSubstr("Parse error at 1:1: Expected '||'"))
   );
}

TEST(RhyQlLexer, partialColonAtEofThrows) {
   EXPECT_THAT(
      []() {
         Lexer lexer(":");
         (void)lexer.nextToken();
      },
      ThrowsMessage<ParseException>(
         ::testing::HasSubstr("Parse error at 1:1: Expected '::' or ':='")
      )
   );
}

TEST(RhyQlLexer, lessThanAtEofProducesLessThan) {
   Lexer lexer("<");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::LESS_THAN);
   EXPECT_EQ(tokens[1].type, TokenType::END_OF_FILE);
}

TEST(RhyQlLexer, greaterThanAtEofProducesGreaterThan) {
   Lexer lexer(">");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::GREATER_THAN);
   EXPECT_EQ(tokens[1].type, TokenType::END_OF_FILE);
}

TEST(RhyQlLexer, quotedIdentifierWithEmbeddedNewline) {
   Lexer lexer("\"col\nname\"");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[0].getStringValue(), "col\nname");
}

TEST(RhyQlLexer, whitespaceOnlyProducesEof) {
   Lexer lexer("   ");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 1);
   EXPECT_EQ(tokens[0].type, TokenType::END_OF_FILE);
}

TEST(RhyQlLexer, commentOnlyProducesEof) {
   Lexer lexer("-- foo");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 1);
   EXPECT_EQ(tokens[0].type, TokenType::END_OF_FILE);
}

TEST(RhyQlLexer, emptyQuotedIdentifierProducesEmptyString) {
   Lexer lexer(R"("")");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[0].getStringValue(), "");
}

TEST(RhyQlLexer, tokenizesMinusToken) {
   Lexer lexer("-");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::MINUS);
   EXPECT_EQ(tokens[1].type, TokenType::END_OF_FILE);
}

TEST(RhyQlLexer, dashFollowedByIdentifier) {
   Lexer lexer("-x");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 3);
   EXPECT_EQ(tokens[0].type, TokenType::MINUS);
   EXPECT_EQ(tokens[1].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[1].getStringValue(), "x");
}

TEST(RhyQlLexer, multipleConsecutiveComments) {
   Lexer lexer("-- first\n-- second\na");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[0].getStringValue(), "a");
   EXPECT_EQ(tokens[1].type, TokenType::END_OF_FILE);
}

namespace {

void expectLexerError(std::string_view input, const std::string& expected_message) {
   EXPECT_THAT(
      [&]() {
         Lexer lexer(input);
         (void)lexer.tokenizeAll();
      },
      ::testing::ThrowsMessage<ParseException>(::testing::Eq(expected_message))
   );
}

}  // namespace

TEST(RhyQlLexer, treatsNonBreakingSpaceAsWhitespace) {
   Lexer lexer(
      "a\xC2\xA0"
      "b"
   );
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 3);
   EXPECT_EQ(tokens[0].getStringValue(), "a");
   EXPECT_EQ(tokens[1].getStringValue(), "b");
   EXPECT_EQ(tokens[1].location.line, 1);
   EXPECT_EQ(tokens[1].location.column, 3);
}

TEST(RhyQlLexer, treatsOtherUnicodeWhiteSpaceAsWhitespace) {
   for (const std::string whitespace : {
           "\xC2\x85",      // U+0085 next line
           "\xE1\x9A\x80",  // U+1680 ogham space mark
           "\xE2\x80\x83",  // U+2003 em space
           "\xE2\x80\xAF",  // U+202F narrow no-break space
           "\xE2\x81\x9F",  // U+205F medium mathematical space
           "\xE3\x80\x80",  // U+3000 ideographic space
        }) {
      const std::string input = "a" + whitespace + "b";
      Lexer lexer(input);
      auto tokens = lexer.tokenizeAll();
      ASSERT_EQ(tokens.size(), 3) << input;
      EXPECT_EQ(tokens[0].getStringValue(), "a");
      EXPECT_EQ(tokens[1].getStringValue(), "b");
      EXPECT_EQ(tokens[1].location.column, 3);
   }
}

TEST(RhyQlLexer, unicodeLineSeparatorsDoNotStartANewLine) {
   Lexer lexer(
      "a\xE2\x80\xA8"
      "b\xC2\x85"
      "c"
   );
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 4);
   EXPECT_EQ(tokens[1].location.line, 1);
   EXPECT_EQ(tokens[1].location.column, 3);
   EXPECT_EQ(tokens[2].location.line, 1);
   EXPECT_EQ(tokens[2].location.column, 5);
}

TEST(RhyQlLexer, skipsLeadingByteOrderMark) {
   Lexer lexer(
      "\xEF\xBB\xBF"
      "a"
   );
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].getStringValue(), "a");
   EXPECT_EQ(tokens[0].location.line, 1);
   EXPECT_EQ(tokens[0].location.column, 1);
}

TEST(RhyQlLexer, byteOrderMarkOnlyProducesEof) {
   Lexer lexer("\xEF\xBB\xBF");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 1);
   EXPECT_EQ(tokens[0].type, TokenType::END_OF_FILE);
}

TEST(RhyQlLexer, byteOrderMarkInTheMiddleIsRejected) {
   expectLexerError("a\xEF\xBB\xBF", "Parse error at 1:2: Unexpected character U+FEFF");
}

TEST(RhyQlLexer, rejectsNonAsciiCharacterOutsideLiterals) {
   expectLexerError("a \xC3\xA9", "Parse error at 1:3: Unexpected character U+00E9");
}

TEST(RhyQlLexer, rejectsNonAsciiCharacterInsideIdentifier) {
   expectLexerError("caf\xC3\xA9", "Parse error at 1:4: Unexpected character U+00E9");
}

TEST(RhyQlLexer, reportsCodepointsAboveTheBasicMultilingualPlane) {
   expectLexerError("\xF0\x9F\x98\x80", "Parse error at 1:1: Unexpected character U+1F600");
}

TEST(RhyQlLexer, keepsAsciiUnexpectedCharacterMessage) {
   expectLexerError("a @", "Parse error at 1:3: Unexpected character '@'");
}

TEST(RhyQlLexer, rejectsNulByteAsCodepointInsteadOfTreatingItAsEof) {
   expectLexerError(
      std::string_view("a \x00", 3), "Parse error at 1:3: Unexpected character U+0000"
   );
}

TEST(RhyQlLexer, rejectsControlCharacterAsCodepoint) {
   expectLexerError("a \x01", "Parse error at 1:3: Unexpected character U+0001");
}

TEST(RhyQlLexer, rejectsBellCharacterAsCodepoint) {
   expectLexerError("a \x07", "Parse error at 1:3: Unexpected character U+0007");
}

TEST(RhyQlLexer, rejectsDeleteCharacterAsCodepoint) {
   expectLexerError("a \x7F", "Parse error at 1:3: Unexpected character U+007F");
}

TEST(RhyQlLexer, rejectsLoneLeadByte) {
   expectLexerError("\xC3", "Parse error at 1:1: Invalid UTF-8 byte 0xC3");
}

TEST(RhyQlLexer, rejectsLeadByteFollowedByAscii) {
   expectLexerError(
      "a \xC3"
      "b",
      "Parse error at 1:3: Invalid UTF-8 byte 0xC3"
   );
}

TEST(RhyQlLexer, rejectsSequenceTruncatedByEndOfInput) {
   expectLexerError("a \xE2\x80", "Parse error at 1:3: Invalid UTF-8 byte 0xE2");
}

TEST(RhyQlLexer, rejectsStrayContinuationByte) {
   expectLexerError("a \x80", "Parse error at 1:3: Invalid UTF-8 byte 0x80");
}

TEST(RhyQlLexer, rejectsOverlongEncoding) {
   expectLexerError("\xC0\x80", "Parse error at 1:1: Invalid UTF-8 byte 0xC0");
   expectLexerError("\xE0\x80\x80", "Parse error at 1:1: Invalid UTF-8 byte 0xE0");
}

TEST(RhyQlLexer, rejectsEncodedSurrogate) {
   expectLexerError("\xED\xA0\x80", "Parse error at 1:1: Invalid UTF-8 byte 0xED");
}

TEST(RhyQlLexer, rejectsCodepointsAboveUnicodeRange) {
   expectLexerError("\xF4\x90\x80\x80", "Parse error at 1:1: Invalid UTF-8 byte 0xF4");
   expectLexerError("\xFF", "Parse error at 1:1: Invalid UTF-8 byte 0xFF");
}

TEST(RhyQlLexer, rejectsInvalidUtf8InsideStringLiteral) {
   expectLexerError("'ab\xC3'", "Parse error at 1:4: Invalid UTF-8 byte 0xC3");
}

TEST(RhyQlLexer, rejectsInvalidUtf8InsideQuotedIdentifier) {
   expectLexerError("\"ab\xFF\"", "Parse error at 1:4: Invalid UTF-8 byte 0xFF");
}

TEST(RhyQlLexer, rejectsInvalidUtf8InsideComment) {
   expectLexerError("-- ab\xFF\na", "Parse error at 1:6: Invalid UTF-8 byte 0xFF");
}

TEST(RhyQlLexer, preservesNonAsciiInsideStringLiteral) {
   Lexer lexer("'caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80'");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::STRING_LITERAL);
   EXPECT_EQ(tokens[0].getStringValue(), "caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80");
}

TEST(RhyQlLexer, preservesNonAsciiInsideQuotedIdentifier) {
   Lexer lexer("\"caf\xC3\xA9\"");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].type, TokenType::IDENTIFIER);
   EXPECT_EQ(tokens[0].getStringValue(), "caf\xC3\xA9");
}

TEST(RhyQlLexer, preservesNonBreakingSpaceInsideStringLiteral) {
   Lexer lexer(
      "'a\xC2\xA0"
      "b'"
   );
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(
      tokens[0].getStringValue(),
      "a\xC2\xA0"
      "b"
   );
}

TEST(RhyQlLexer, countsColumnsInCodepointsNotBytes) {
   Lexer lexer("'\xC3\xA9' x");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 3);
   EXPECT_EQ(tokens[1].getStringValue(), "x");
   EXPECT_EQ(tokens[1].location.column, 5);
}

TEST(RhyQlLexer, skipsNonAsciiInsideComment) {
   Lexer lexer("-- caf\xC3\xA9 \xE2\x82\xAC\na");
   auto tokens = lexer.tokenizeAll();
   ASSERT_EQ(tokens.size(), 2);
   EXPECT_EQ(tokens[0].getStringValue(), "a");
   EXPECT_EQ(tokens[0].location.line, 2);
   EXPECT_EQ(tokens[0].location.column, 1);
}
