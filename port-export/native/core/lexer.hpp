#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace prometheus {

enum class TokenKind : std::uint8_t { symbol, identifier, number, string_literal, comment };

struct Token {
  TokenKind kind;
  std::size_t begin;  // UTF-16 code-unit offset, compatible with JavaScript String.slice.
  std::size_t end;
  bool terminated = true;
};

struct LexError {
  std::size_t offset;
  const char* message;
};

// Tokenizes a UTF-16 Lua/Luau source buffer. Whitespace is omitted; comments
// are returned so callers can choose whether to retain them.
std::vector<Token> lex(std::u16string_view source);

}  // namespace prometheus
