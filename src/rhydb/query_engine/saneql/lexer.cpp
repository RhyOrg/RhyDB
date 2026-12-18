#include "rhydb/query_engine/saneql/lexer.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <optional>

#include <fast_float/fast_float.h>
#include <fmt/format.h>
#include <simdutf.h>

#include "rhydb/common/panic.h"
#include "rhydb/query_engine/saneql/parse_exception.h"

namespace rhydb::query_engine::saneql {

namespace {

constexpr unsigned char FIRST_NON_ASCII_BYTE = 0x80;
constexpr std::string_view UTF8_BYTE_ORDER_MARK = "\xEF\xBB\xBF";

bool isAsciiByte(char byte) {
   return static_cast<unsigned char>(byte) < FIRST_NON_ASCII_BYTE;
}

bool isPrintableAsciiByte(char byte) {
   const auto value = static_cast<unsigned char>(byte);
   // Printable ASCII range, excluding control characters (< 0x20) and DEL (0x7F).
   return value >= 0x20 && value < 0x7F;
}

/// Identifiers are ASCII: they start with a letter or `_` and continue with letters, digits and
/// `_`.
bool isIdentifierStart(char character) {
   return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
          character == '_';
}

bool isIdentifierContinue(char character) {
   return isIdentifierStart(character) || (character >= '0' && character <= '9');
}

/// A word that the lexer reads as its own token instead of as an identifier.
struct Keyword {
   std::string_view spelling;
   TokenType type;
   TokenValue value;
};

constexpr std::array KEYWORDS{
   Keyword{.spelling = "true", .type = TokenType::BOOL_LITERAL, .value = true},
   Keyword{.spelling = "false", .type = TokenType::BOOL_LITERAL, .value = false},
   Keyword{.spelling = "null", .type = TokenType::NULL_LITERAL, .value = std::monostate{}},
   Keyword{.spelling = "let", .type = TokenType::LET, .value = std::monostate{}},
};

std::optional<Keyword> findKeyword(std::string_view word) {
   for (const Keyword& keyword : KEYWORDS) {
      if (keyword.spelling == word) {
         return keyword;
      }
   }
   return std::nullopt;
}

size_t utf8SequenceLength(unsigned char lead_byte) {
   if (lead_byte >= 0xC2 && lead_byte <= 0xDF) {
      return 2;
   }
   if (lead_byte >= 0xE0 && lead_byte <= 0xEF) {
      return 3;
   }
   if (lead_byte >= 0xF0 && lead_byte <= 0xF4) {
      return 4;
   }
   return 0;
}

}  // namespace

bool isKeyword(std::string_view word) {
   return findKeyword(word).has_value();
}

bool isPlainIdentifier(std::string_view name) {
   return !name.empty() && isIdentifierStart(name.front()) &&
          std::ranges::all_of(name, isIdentifierContinue) && !isKeyword(name);
}

Lexer::Lexer(std::string_view input)
    : input(input) {
   // A leading byte order mark is not part of the query. It does not count as a column.
   if (input.starts_with(UTF8_BYTE_ORDER_MARK)) {
      position = UTF8_BYTE_ORDER_MARK.size();
   }
}

bool Lexer::isAtEnd() const {
   return position >= input.size();
}

char Lexer::peekByte() const {
   if (isAtEnd()) {
      return '\0';
   }
   return input[position];
}

char Lexer::peekNextByte() const {
   if (position + 1 >= input.size()) {
      return '\0';
   }
   return input[position + 1];
}

char Lexer::advanceByte() {
   RHYDB_ASSERT(!isAtEnd());
   const char current = input[position];
   RHYDB_ASSERT(isAsciiByte(current));
   position++;
   if (current == '\n') {
      current_location.line++;
      current_location.column = 1;
   } else {
      current_location.column++;
   }
   return current;
}

Lexer::Codepoint Lexer::peekCodepoint() const {
   RHYDB_ASSERT(!isAtEnd());
   const auto lead_byte = static_cast<unsigned char>(input[position]);
   if (lead_byte < FIRST_NON_ASCII_BYTE) {
      return {.value = lead_byte, .byte_length = 1};
   }

   const size_t byte_length = utf8SequenceLength(lead_byte);
   if (byte_length == 0 || position + byte_length > input.size()) {
      throw ParseException(current_location, "Invalid UTF-8 byte 0x{:02X}", lead_byte);
   }

   char32_t value = 0;
   const auto result =
      simdutf::convert_utf8_to_utf32_with_errors(input.data() + position, byte_length, &value);
   if (result.error != simdutf::error_code::SUCCESS || result.count != 1) {
      throw ParseException(current_location, "Invalid UTF-8 byte 0x{:02X}", lead_byte);
   }
   return {.value = value, .byte_length = byte_length};
}

std::string_view Lexer::consumeCodepoint() {
   const Codepoint codepoint = peekCodepoint();
   const std::string_view bytes = input.substr(position, codepoint.byte_length);
   position += codepoint.byte_length;
   if (codepoint.value == '\n') {
      current_location.line++;
      current_location.column = 1;
   } else {
      current_location.column++;
   }
   return bytes;
}

bool Lexer::isUnicodeWhitespace(char32_t codepoint) {
   // Unicode White_Space property
   return (codepoint >= 0x0009 && codepoint <= 0x000D) || codepoint == 0x0020 ||
          codepoint == 0x0085 || codepoint == 0x00A0 || codepoint == 0x1680 ||
          (codepoint >= 0x2000 && codepoint <= 0x200A) || codepoint == 0x2028 ||
          codepoint == 0x2029 || codepoint == 0x202F || codepoint == 0x205F || codepoint == 0x3000;
}

void Lexer::skipWhitespace() {
   while (!isAtEnd()) {
      const char current = peekByte();
      if (
         current == ' ' || current == '\t' || current == '\n' || current == '\v' ||
         current == '\f' || current == '\r'
      ) {
         advanceByte();
      } else if (current == '-' && peekNextByte() == '-') {
         while (!isAtEnd() && peekByte() != '\n') {
            consumeCodepoint();
         }
      } else if (!isAsciiByte(current)) {
         if (!isUnicodeWhitespace(peekCodepoint().value)) {
            break;
         }
         consumeCodepoint();
      } else {
         break;
      }
   }
}

Token Lexer::makeToken(TokenType type, SourceLocation loc) {
   return makeToken(type, std::monostate{}, loc);
}

Token Lexer::makeToken(TokenType type, TokenValue value, SourceLocation loc) {
   return Token{.type = type, .value = std::move(value), .location = loc};
}

Token Lexer::readString() {
   const SourceLocation start = current_location;
   RHYDB_ASSERT(peekByte() == '\'');
   advanceByte();

   std::string result;
   while (!isAtEnd()) {
      if (peekByte() == '\'') {
         advanceByte();
         if (!isAtEnd() && peekByte() == '\'') {
            advanceByte();
            // Escaped single quote: '' -> '
            result += '\'';
         } else {
            return makeToken(TokenType::STRING_LITERAL, std::move(result), start);
         }
      } else {
         result += consumeCodepoint();
      }
   }
   throw ParseException(start, "Unterminated string literal");
}

Token Lexer::readQuotedIdentifier() {
   const SourceLocation start = current_location;

   RHYDB_ASSERT(peekByte() == '"');
   advanceByte();

   std::string result;
   while (!isAtEnd()) {
      if (peekByte() == '"') {
         advanceByte();
         if (!isAtEnd() && peekByte() == '"') {
            advanceByte();
            // Escaped double quote: "" -> "
            result += '"';
         } else {
            return makeToken(TokenType::IDENTIFIER, std::move(result), start);
         }
      } else {
         result += consumeCodepoint();
      }
   }
   throw ParseException(start, "Unterminated quoted identifier");
}

Token Lexer::readNumber() {
   const SourceLocation start = current_location;
   const size_t num_start = position;

   bool is_float = false;
   while (!isAtEnd() &&
          (std::isalnum(static_cast<unsigned char>(peekByte())) || peekByte() == '.')) {
      const char current = advanceByte();
      if (current == '.') {
         is_float = true;
      } else if (current == 'e' || current == 'E') {
         // Scientific notation such as 9.0E-4
         is_float = true;
         if (!isAtEnd() && (peekByte() == '+' || peekByte() == '-')) {
            advanceByte();
         }
      }
   }

   const std::string_view num_str = input.substr(num_start, position - num_start);

   if (is_float) {
      double val = 0;
      auto [ptr, ec] = fast_float::from_chars(num_str.data(), num_str.data() + num_str.size(), val);
      if (ec != std::errc() || ptr != num_str.data() + num_str.size()) {
         throw ParseException(start, "Invalid float literal");
      }
      return makeToken(TokenType::FLOAT_LITERAL, val, start);
   }

   uint64_t val = 0;
   auto [ptr, ec] = fast_float::from_chars(num_str.data(), num_str.data() + num_str.size(), val);
   if (ec != std::errc() || ptr != num_str.data() + num_str.size()) {
      throw ParseException(start, "Invalid integer literal");
   }
   return makeToken(TokenType::INT_LITERAL, val, start);
}

Token Lexer::readIdentifierOrKeyword() {
   const SourceLocation start = current_location;
   const size_t id_start = position;

   while (!isAtEnd() && isIdentifierContinue(peekByte())) {
      advanceByte();
   }

   const std::string_view identifier = input.substr(id_start, position - id_start);

   if (const auto keyword = findKeyword(identifier)) {
      return makeToken(keyword->type, keyword->value, start);
   }

   return makeToken(TokenType::IDENTIFIER, std::string{identifier}, start);
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
Token Lexer::nextToken() {
   skipWhitespace();

   if (isAtEnd()) {
      return makeToken(TokenType::END_OF_FILE, current_location);
   }

   const SourceLocation start = current_location;
   char current = peekByte();

   if (current == '"') {
      return readQuotedIdentifier();
   }

   if (current == '\'') {
      return readString();
   }

   if (std::isdigit(static_cast<unsigned char>(current))) {
      return readNumber();
   }

   if (isIdentifierStart(current)) {
      return readIdentifierOrKeyword();
   }

   switch (current) {
      case '.':
         advanceByte();
         return makeToken(TokenType::DOT, start);
      case ',':
         advanceByte();
         return makeToken(TokenType::COMMA, start);
      case '(':
         advanceByte();
         return makeToken(TokenType::LEFT_PAREN, start);
      case ')':
         advanceByte();
         return makeToken(TokenType::RIGHT_PAREN, start);
      case '{':
         advanceByte();
         return makeToken(TokenType::LEFT_BRACE, start);
      case '}':
         advanceByte();
         return makeToken(TokenType::RIGHT_BRACE, start);
      case '[':
         advanceByte();
         return makeToken(TokenType::LEFT_BRACKET, start);
      case ']':
         advanceByte();
         return makeToken(TokenType::RIGHT_BRACKET, start);
      case '!':
         advanceByte();
         return makeToken(TokenType::NOT, start);
      case '=':
         advanceByte();
         return makeToken(TokenType::EQUALS, start);
      case '<':
         advanceByte();
         if (!isAtEnd() && peekByte() == '>') {
            advanceByte();
            return makeToken(TokenType::NOT_EQUALS, start);
         }
         if (!isAtEnd() && peekByte() == '=') {
            advanceByte();
            return makeToken(TokenType::LESS_EQUAL, start);
         }
         return makeToken(TokenType::LESS_THAN, start);
      case '>':
         advanceByte();
         if (!isAtEnd() && peekByte() == '=') {
            advanceByte();
            return makeToken(TokenType::GREATER_EQUAL, start);
         }
         return makeToken(TokenType::GREATER_THAN, start);
      case '&':
         advanceByte();
         if (!isAtEnd() && peekByte() == '&') {
            advanceByte();
            return makeToken(TokenType::AND, start);
         }
         throw ParseException(start, "Expected '&&'");
      case '|':
         advanceByte();
         if (!isAtEnd() && peekByte() == '|') {
            advanceByte();
            return makeToken(TokenType::OR, start);
         }
         throw ParseException(start, "Expected '||'");
      case ':':
         advanceByte();
         if (!isAtEnd() && peekByte() == ':') {
            advanceByte();
            return makeToken(TokenType::DOUBLE_COLON, start);
         }
         if (!isAtEnd() && peekByte() == '=') {
            advanceByte();
            return makeToken(TokenType::COLON_EQUALS, start);
         }
         throw ParseException(start, "Expected '::' or ':='");
      case '-':
         advanceByte();
         return makeToken(TokenType::MINUS, start);
      case '+':
         advanceByte();
         return makeToken(TokenType::PLUS, start);
      default:
         if (!isAsciiByte(current)) {
            // Throws for invalid UTF-8; otherwise the character is valid but not allowed here.
            const Codepoint codepoint = peekCodepoint();
            throw ParseException(
               start, "Unexpected character U+{:04X}", static_cast<uint32_t>(codepoint.value)
            );
         }
         if (!isPrintableAsciiByte(current)) {
            // Control characters (incl. NUL) and DEL: report the code point so the raw
            // byte never ends up in the error message or the response body.
            advanceByte();
            throw ParseException(
               start,
               "Unexpected character U+{:04X}",
               static_cast<uint32_t>(static_cast<unsigned char>(current))
            );
         }
         advanceByte();
         throw ParseException(start, "Unexpected character '{}'", current);
   }
}

std::vector<Token> Lexer::tokenizeAll() {
   std::vector<Token> tokens;
   while (true) {
      const Token token = nextToken();
      tokens.push_back(token);
      if (token.type == TokenType::END_OF_FILE) {
         break;
      }
   }
   return tokens;
}

}  // namespace rhydb::query_engine::saneql
