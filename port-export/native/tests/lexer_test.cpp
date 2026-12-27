#include "../core/lexer.hpp"

#include <cassert>
#include <string>
#include <string_view>

using prometheus::TokenKind;

int main() {
  const std::u16string source = u"--[=[🙂 comment]=]\r\nlocal v1 = [==[hello\nworld]==]; return .5e2, 0x1.fp3, 0b11, x // 2, obj.Name";
  const auto tokens = prometheus::lex(source);
  assert(tokens.size() == 20);
  assert(tokens[0].kind == TokenKind::comment);
  assert(tokens[0].begin == 0 && tokens[0].end == 18); // UTF-16 units, emoji is two.
  assert(tokens[1].kind == TokenKind::identifier);
  assert(std::u16string_view(source).substr(tokens[1].begin, tokens[1].end - tokens[1].begin) == u"local");
  assert(tokens[4].kind == TokenKind::string_literal);
  assert(std::u16string_view(source).substr(tokens[4].begin, tokens[4].end - tokens[4].begin) == u"[==[hello\nworld]==]");
  bool saw_floor_division = false;
  for (const auto& token : tokens) {
    if (token.kind == TokenKind::symbol && std::u16string_view(source).substr(token.begin, token.end - token.begin) == u"//") saw_floor_division = true;
  }
  assert(saw_floor_division);
  const auto malformed = prometheus::lex(u"return \"unterminated");
  assert(malformed.size() == 2 && malformed.back().kind == TokenKind::string_literal);
}
