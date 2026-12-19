#include "frontend.hpp"

#include <vector>

namespace prometheus {
namespace {

using S = std::u16string;
using View = std::u16string_view;

// JavaScript WhiteSpace and LineTerminator characters (used by \s and trim()).
bool js_space(char16_t c) {
  return c == u' ' || c == u'\t' || c == u'\n' || c == u'\r' || c == 0x0b || c == 0x0c ||
         c == 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 ||
         c == 0x202f || c == 0x205f || c == 0x3000 || c == 0xfeff;
}

// Line terminators: the characters that `.` does not match in JavaScript regexes.
bool line_terminator(char16_t c) { return c == u'\n' || c == u'\r' || c == 0x2028 || c == 0x2029; }

bool word_char(char16_t c) {
  return (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z') || (c >= u'0' && c <= u'9') || c == u'_';
}

bool digit(char16_t c) { return c >= u'0' && c <= u'9'; }

S trim(View value) {
  std::size_t begin = 0, end = value.size();
  while (begin < end && js_space(value[begin])) ++begin;
  while (end > begin && js_space(value[end - 1])) --end;
  return S(value.substr(begin, end - begin));
}

bool starts_with_at(View source, std::size_t at, View needle) {
  return at <= source.size() && source.substr(at, needle.size()) == needle;
}

}  // namespace

S strip_comments(View source) {
  if (source.find(u"--") == View::npos) return S(source);
  std::vector<S> parts;
  std::size_t start = 0, at = 0;
  const std::size_t length = source.size();
  while (at < length) {
    const char16_t ch = source[at];
    if (ch == u'"' || ch == u'\'') {
      at += 1;
      while (at < length && source[at] != ch) at += source[at] == u'\\' ? 2 : 1;
      at += 1;
    } else if (starts_with_at(source, at, u"[[")) {
      const auto end = source.find(u"]]", at + 2);
      if (end == View::npos) break;
      at = end + 2;
    } else if (starts_with_at(source, at, u"--")) {
      // Copy only at comment boundaries, not once per character of a large string table.
      if (at > start) {
        parts.emplace_back(source.substr(start, at - start));
        if (source[at - 1] != u'\n') parts.emplace_back(u"\n");
      }
      const bool block = starts_with_at(source, at + 2, u"[[");
      const auto end = block ? source.find(u"]]", at + 4) : source.find(u'\n', at + 2);
      at = end == View::npos ? length : end + (block ? 2 : 0);
      start = at;
    } else {
      at += 1;
    }
  }
  if (!start) return S(source);
  parts.emplace_back(source.substr(start));
  S out;
  for (const auto& part : parts) out += part;
  return out;
}

namespace {

// /return\s*\(\s*function/
bool return_function(View source) {
  for (std::size_t i = source.find(u"return"); i != View::npos; i = source.find(u"return", i + 1)) {
    std::size_t j = i + 6;
    while (j < source.size() && js_space(source[j])) ++j;
    if (j >= source.size() || source[j] != u'(') continue;
    ++j;
    while (j < source.size() && js_space(source[j])) ++j;
    if (source.substr(j, 8) == u"function") return true;
  }
  return false;
}

// /while\s+|repeat\s+|for\s+/
bool loop_keyword(View source) {
  for (View keyword : {View(u"while"), View(u"repeat"), View(u"for")}) {
    for (std::size_t i = source.find(keyword); i != View::npos; i = source.find(keyword, i + 1)) {
      const std::size_t j = i + keyword.size();
      if (j < source.size() && js_space(source[j])) return true;
    }
  }
  return false;
}

// /["'].{2,}["']/ : two quote characters at least three apart on one line.
bool quoted_pair(View source) {
  std::size_t first = View::npos, last = View::npos;
  auto finish = [&]() {
    if (first != View::npos && last != View::npos && last - first >= 3) return true;
    first = last = View::npos;
    return false;
  };
  for (std::size_t i = 0; i < source.size(); ++i) {
    const char16_t c = source[i];
    if (line_terminator(c)) {
      if (finish()) return true;
    } else if (c == u'"' || c == u'\'') {
      if (first == View::npos) first = i;
      last = i;
    }
  }
  return finish();
}

// /\b(?:string\.char|string\.sub|table\.concat|setmetatable|getmetatable)\b/
bool risky_call(View source) {
  static const View names[] = {u"string.char", u"string.sub", u"table.concat", u"setmetatable", u"getmetatable"};
  for (View name : names) {
    for (std::size_t i = source.find(name); i != View::npos; i = source.find(name, i + 1)) {
      const bool before = i == 0 || !word_char(source[i - 1]);
      const std::size_t end = i + name.size();
      const bool after = end == source.size() || !word_char(source[end]);
      if (before && after) return true;
    }
  }
  return false;
}

}  // namespace

std::optional<S> simple_format(View source) {
  const S clean = trim(strip_comments(source));
  if (clean.empty()) return S();
  if (return_function(clean)) return std::nullopt;
  if (loop_keyword(clean) && quoted_pair(clean)) return std::nullopt;
  if (clean.size() > 160 && risky_call(clean)) return std::nullopt;
  std::vector<S> rows;
  std::size_t start = 0;
  for (std::size_t i = 0; i <= clean.size(); ++i) {
    if (i == clean.size() || clean[i] == u';') {
      S row = trim(View(clean).substr(start, i - start));
      if (!row.empty()) rows.push_back(row);
      start = i + 1;
    }
  }
  S out;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    if (i) out += u";\n";
    out += rows[i];
  }
  return out + u"\n";
}

S normalize_source(View source) {
  S value;
  for (std::size_t i = 0; i < source.size(); ++i) {
    if (source[i] == u'\r' && i + 1 < source.size() && source[i + 1] == u'\n') continue;
    value.push_back(source[i]);
  }
  value = trim(value);
  return value.empty() ? S(u"\n") : value + u"\n";
}

namespace {
// /^p\d+$/
bool generated_parameter(View token) {
  if (token.size() < 2 || token[0] != u'p') return false;
  for (std::size_t i = 1; i < token.size(); ++i) if (!digit(token[i])) return false;
  return true;
}
}  // namespace

S roles_source(View source) {
  bool has_p_digit = false;
  for (std::size_t i = 0; i + 1 < source.size(); ++i) {
    if (source[i] == u'p' && digit(source[i + 1])) { has_p_digit = true; break; }
  }
  if (!has_p_digit) return S(source);

  // Emulates the global regex /--|\[\[|["']|[A-Za-z_]\w*/g with lastIndex handling.
  std::vector<S> parts;
  std::size_t start = 0;
  std::size_t last_index = 0;
  const std::size_t n = source.size();
  for (;;) {
    std::size_t at = last_index;
    View token;
    bool found = false;
    for (; at < n && !found; ++at) {
      const char16_t c = source[at];
      if (c == u'-' && at + 1 < n && source[at + 1] == u'-') { token = source.substr(at, 2); found = true; }
      else if (c == u'[' && at + 1 < n && source[at + 1] == u'[') { token = source.substr(at, 2); found = true; }
      else if (c == u'"' || c == u'\'') { token = source.substr(at, 1); found = true; }
      else if ((c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z') || c == u'_') {
        std::size_t end = at + 1;
        while (end < n && word_char(source[end])) ++end;
        token = source.substr(at, end - at);
        found = true;
      }
    }
    if (!found) break;
    const std::size_t index = at - 1;  // `at` was advanced once past the match
    last_index = index + token.size();
    if (token == u"--") {
      const auto end = source.find(u'\n', last_index);
      if (end == View::npos) break;
      last_index = end + 1;
    } else if (token == u"[[") {
      const auto end = source.find(u"]]", last_index);
      if (end == View::npos) break;
      last_index = end + 2;
    } else if (token == u"\"" || token == u"'") {
      std::size_t scan = last_index;
      while (scan < n && source[scan] != token[0]) scan += source[scan] == u'\\' ? 2 : 1;
      last_index = scan + 1;
    } else if (generated_parameter(token)) {
      parts.emplace_back(source.substr(start, index - start));
      parts.emplace_back(u"f");
      start = index;
    }
    if (last_index > n) break;
  }
  if (parts.empty()) return S(source);
  parts.emplace_back(source.substr(start));
  S out;
  for (const auto& part : parts) out += part;
  return out;
}

}  // namespace prometheus
