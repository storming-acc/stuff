#include "lexer.hpp"

#include <string_view>

namespace prometheus {
namespace {
bool digit(char16_t c) { return c >= u'0' && c <= u'9'; }
bool alpha(char16_t c) {
  return c == u'_' || (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z') || c >= 0x80;
}
bool hex(char16_t c) {
  return digit(c) || (c >= u'a' && c <= u'f') || (c >= u'A' && c <= u'F');
}
bool space(char16_t c) { return c == u' ' || (c >= u'\t' && c <= u'\r'); }

// Consume Lua's [=[...]=] form and leave pos unchanged when no opener exists.
bool long_bracket(std::u16string_view s, std::size_t& pos, bool* terminated = nullptr) {
  if (pos >= s.size() || s[pos] != u'[') return false;
  std::size_t p = pos + 1;
  while (p < s.size() && s[p] == u'=') ++p;
  if (p >= s.size() || s[p] != u'[') return false;
  if (terminated) *terminated = false;
  const std::size_t level = p - pos - 1;
  p += 1;
  while (p < s.size()) {
    if (s[p] != u']') { ++p; continue; }
    std::size_t q = p + 1;
    while (q < s.size() && s[q] == u'=') ++q;
    if (q - p - 1 == level && q < s.size() && s[q] == u']') {
      pos = q + 1;
      if (terminated) *terminated = true;
      return true;
    }
    p = q;
  }
  pos = s.size();
  return true;
}

std::size_t symbol_width(std::u16string_view s, std::size_t p) {
  const char16_t a = s[p], b = p + 1 < s.size() ? s[p + 1] : 0;
  const char16_t c = p + 2 < s.size() ? s[p + 2] : 0;
  if (a == u'.' && b == u'.') return c == u'.' || c == u'=' ? 3 : 2;
  if (a == u':' && b == u':') return 2;
  if ((a == u'<' || a == u'>') && b == a) return 2; // Luau shifts.
  if ((a == u'<' || a == u'>' || a == u'/' || a == u'-' || a == u':' ||
       a == u'+' || a == u'*' || a == u'%' || a == u'^' || a == u'=' || a == u'~') && b == u'=') return 2;
  if (a == u'/' && b == u'/') return 2;
  if (a == u'-' && b == u'>') return 2;
  return 1;
}
}  // namespace

std::vector<Token> lex(std::u16string_view source) {
  std::vector<Token> tokens;
  tokens.reserve(source.size() / 3 + 1);
  std::size_t p = 0;
  while (p < source.size()) {
    const char16_t c = source[p];
    if (space(c)) { ++p; continue; }
    const std::size_t begin = p;
    if (c == u'-' && p + 1 < source.size() && source[p + 1] == u'-') {
      p += 2;
      const std::size_t before = p;
      bool terminated = true;
      if (!long_bracket(source, p, &terminated)) {
        p = before;
        while (p < source.size() && source[p] != u'\n' && source[p] != u'\r') ++p;
      }
      tokens.push_back({TokenKind::comment, begin, p, terminated});
      continue;
    }
    if (c == u'[') {
      std::size_t after = p;
      bool terminated = true;
      if (long_bracket(source, after, &terminated)) {
        tokens.push_back({TokenKind::string_literal, begin, after, terminated});
        p = after;
        continue;
      }
    }
    if (c == u'\'' || c == u'"' || c == u'`') {
      const char16_t quote = c;
      ++p;
      bool terminated = false;
      while (p < source.size()) {
        if (source[p] == u'\\') { p += p + 1 < source.size() ? 2 : 1; continue; }
        if (source[p++] == quote) { terminated = true; break; }
      }
      tokens.push_back({TokenKind::string_literal, begin, p, terminated});
      continue;
    }
    if (digit(c) || (c == u'.' && p + 1 < source.size() && digit(source[p + 1]))) {
      if (c == u'0' && p + 1 < source.size() && (source[p + 1] == u'x' || source[p + 1] == u'X')) {
        p += 2;
        while (p < source.size() && (hex(source[p]) || source[p] == u'.')) ++p;
        if (p < source.size() && (source[p] == u'p' || source[p] == u'P')) {
          ++p;
          if (p < source.size() && (source[p] == u'+' || source[p] == u'-')) ++p;
          while (p < source.size() && digit(source[p])) ++p;
        }
      } else if (c == u'0' && p + 1 < source.size() && (source[p + 1] == u'b' || source[p + 1] == u'B')) {
        p += 2;
        while (p < source.size() && (source[p] == u'0' || source[p] == u'1')) ++p;
      } else {
        if (c == u'.') ++p;
        while (p < source.size() && digit(source[p])) ++p;
        if (p < source.size() && source[p] == u'.' && (p + 1 == source.size() || source[p + 1] != u'.')) {
          ++p;
          while (p < source.size() && digit(source[p])) ++p;
        }
        if (p < source.size() && (source[p] == u'e' || source[p] == u'E')) {
          ++p;
          if (p < source.size() && (source[p] == u'+' || source[p] == u'-')) ++p;
          while (p < source.size() && digit(source[p])) ++p;
        }
      }
      tokens.push_back({TokenKind::number, begin, p});
      continue;
    }
    if (alpha(c)) {
      ++p;
      while (p < source.size() && (alpha(source[p]) || digit(source[p]))) ++p;
      tokens.push_back({TokenKind::identifier, begin, p});
      continue;
    }
    p += symbol_width(source, p);
    tokens.push_back({TokenKind::symbol, begin, p});
  }
  return tokens;
}
}  // namespace prometheus
