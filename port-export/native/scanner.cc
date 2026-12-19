// Bulk lexer for the parser and the lossless renamer. Offsets are UTF-16
// code units, just like String.slice. No JS callbacks in the scanning loop.
#include <node_api.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace {
// Keep in sync with src/scanner.js.
enum Kind : uint32_t { Op, Word, Number, String, Comment, Escaped, Long, Eof, Keyword, Property };

bool digit(char16_t c) { return c >= '0' && c <= '9'; }
bool letter(char16_t c) { return c == '_' || ((c | 32) >= 'a' && (c | 32) <= 'z'); }
bool hex(char16_t c) { return digit(c) || ((c | 32) >= 'a' && (c | 32) <= 'f'); }
bool newline(char16_t c) { return c == '\n' || c == '\r'; }

// The renamer uses Luau keywords plus `self`. Classify them here instead
// of hashing every identifier in a second pass on the JS side.
bool keyword(std::u16string_view word) {
  switch (word.size()) {
    case 2: return word == u"do" || word == u"if" || word == u"in" || word == u"or";
    case 3: return word == u"and" || word == u"end" || word == u"for" || word == u"nil" || word == u"not";
    case 4: return word == u"else" || word == u"self" || word == u"then" || word == u"true";
    case 5: return word == u"local" || word == u"break" || word == u"false" || word == u"until" || word == u"while";
    case 6: return word == u"return" || word == u"elseif" || word == u"repeat";
    case 8: return word == u"function" || word == u"continue";
    default: return false;
  }
}

// The parser needs compound symbols. The renamer keeps punctuation separate.
unsigned symbolWidth(char16_t a, char16_t b, char16_t c) {
  switch (a) {
    case '.': return b != '.' ? 1 : (c == '.' || c == '=' ? 3 : 2);
    case '<': case '>': return b == a || b == '=' ? 2 : 1;
    case '/': return b == '/' || b == '=' ? 2 : 1;
    case '-': return b == '>' || b == '=' ? 2 : 1;
    case ':': return b == ':' ? 2 : 1;
    case '+': case '*': case '%': case '^': case '=': case '~': return b == '=' ? 2 : 1;
    case '#': case '(': case ')': case '{': case '}': case '[': case ']':
    case ';': case ',': case '?': case '|': case '&': return 1;
    default: return 0;
  }
}

// A failed strict scan requests the original lexer, which reports detailed
// syntax errors. The tolerant mode also handles Luau string interpolation.
template<bool strict>
class Scanner {
 public:
  Scanner(const char16_t* text, uint32_t length) : s(text), n(length) {
    // Usually two to four code units per token. Cap the initial reservation
    // because one long quoted literal can account for nearly the whole file.
    spans.reserve((strict ? 5 : 3) * (std::min(n, 512u * 1024u) / 2 + 1));
  }
  std::vector<uint32_t> spans;

  bool run() {
    while (pos < n) {
      const char16_t c = s[pos];
      if (newline(c)) { nextLine(); continue; }
      if (c == ' ' || (c >= 9 && c <= 13)) { ++pos; continue; }
      // Leave unusual whitespace / non-ASCII punctuation to the JS lexer.
      if (c >= 128) return false;
      const uint32_t start = pos;
      const uint32_t row = line, column = start - lineStart + 1;
      Kind kind;
      if (c == '-' && s[pos + 1] == '-') {
        pos += 2;
        if (!longBracket()) {
          while (pos < n && s[pos] != '\n' && (!strict || s[pos] != '\r')) ++pos;
        }
        if (strict) continue;
        kind = Comment;
      } else if (c == '[' && longBracket()) {
        kind = strict ? Long : String;
      } else if (c == '\'' || c == '"') {
        kind = String;
        ++pos;
        while (pos < n && s[pos] != c) {
          if (s[pos] == '\\' && pos + 1 < n) {
            if (strict && newline(s[pos + 1])) return false;
            if (strict) kind = Escaped;
            pos += 2;
          } else if (s[pos] == '\n' || (strict && s[pos] == '\r')) break;
          else ++pos;
        }
        if (s[pos] == c) ++pos;
        else if (strict) return false;
      } else if (!strict && (c == '`' || (c == '}' && !interp.empty() && !interp.back()))) {
        if (c == '}') interp.pop_back();
        ++pos;
        while (pos < n) {
          const char16_t x = s[pos++];
          if (x == '\\' && pos < n) ++pos;
          else if (x == '`') break;
          else if (x == '{') { interp.push_back(0); break; }
        }
        kind = String;
      } else if (letter(c)) {
        ++pos;
        while (letter(s[pos]) || digit(s[pos])) ++pos;
        kind = !strict && keyword({s + start, pos - start}) ? Keyword : Word;
      } else if (digit(c) || (c == '.' && digit(s[pos + 1]))) {
        if (strict) number();
        else while (letter(s[pos]) || digit(s[pos]) || s[pos] == '.') ++pos;
        kind = Number;
      } else {
        if (!strict && !interp.empty()) {
          if (c == '{') ++interp.back();
          if (c == '}') --interp.back();
        }
        const unsigned width = strict ? symbolWidth(c, s[pos + 1], s[pos + 2]) : 1;
        if (!width) return false;
        pos += width;
        kind = Op;
      }
      emit(start, kind, row, column);
    }
    if (strict && unterminated) return false;
    if (strict) emit(n, Eof, line, n - lineStart + 1);
    return true;
  }

 private:
  const char16_t* s;  // two zero code units after the input for lookahead
  const uint32_t n;
  uint32_t pos = 0, line = 1, lineStart = 0;
  std::vector<uint32_t> interp;
  bool unterminated = false;

  // A word following '.' or ':' (but not '..') names a member. Inside a
  // table, '{ name =' or ', name =' introduces a key, not a variable use.
  // Keep the candidate until the token after '=' to distinguish equality.
  std::vector<char16_t> brackets;
  char16_t previous = 0;
  uint32_t previousEnd = 0;
  bool concat = false;
  size_t key = 0;

  Kind classify(uint32_t start, Kind kind) {
    const char16_t op = kind == Op ? s[start] : 0;
    if (key) {
      if (op != '=') key = 0;
      else if (previous == '=') { spans[key] = Word; key = 0; }
      else spans[key] = Property;
    }
    if (kind == Word) {
      if (previous == ':' || (previous == '.' && !concat)) kind = Property;
      else if (!brackets.empty() && brackets.back() == '{' &&
               (previous == '{' || previous == ',' || previous == ';')) key = spans.size() + 2;
    } else if (op == '(' || op == '[' || op == '{') brackets.push_back(op);
    else if (!brackets.empty() && (op == ')' || op == ']' || op == '}')) brackets.pop_back();
    concat = op == '.' && previous == '.' && previousEnd == start;
    previous = op;
    previousEnd = pos;
    return kind;
  }

  void emit(uint32_t start, Kind kind, uint32_t row, uint32_t column) {
    if (!strict && kind != Comment) kind = classify(start, kind);
    spans.push_back(start);
    spans.push_back(pos);
    spans.push_back(kind);
    if (strict) { spans.push_back(row); spans.push_back(column); }
  }

  void nextLine() {
    const char16_t first = s[pos++];
    if (newline(s[pos]) && s[pos] != first) ++pos;
    lineStart = pos;
    ++line;
  }

  bool longBracket() {
    if (s[pos] != '[') return false;
    uint32_t p = pos + 1;
    while (s[p] == '=') ++p;
    if (s[p] != '[') return false;
    const uint32_t level = p - pos - 1;
    pos = p + 1;
    while (pos < n) {
      if (s[pos] == ']') {
        p = pos + 1;
        while (s[p] == '=') ++p;
        if (p - pos - 1 == level && s[p] == ']') { pos = p + 1; return true; }
        pos = p;
      } else if (newline(s[pos])) nextLine();
      else ++pos;
    }
    unterminated = true;
    return true;
  }

  void number() {
    if (s[pos] == '0' && (s[pos + 1] == 'b' || s[pos + 1] == 'B')) {
      pos += 2;
      while (s[pos] == '0' || s[pos] == '1') ++pos;
      return;
    }
    if (s[pos] == '0' && (s[pos + 1] == 'x' || s[pos + 1] == 'X')) {
      pos += 2;
      while (hex(s[pos]) || s[pos] == '.') ++pos;
      if (s[pos] != 'p' && s[pos] != 'P') return;
    } else {
      while (digit(s[pos])) ++pos;
      if (s[pos] == '.') { ++pos; while (digit(s[pos])) ++pos; }
      if (s[pos] != 'e' && s[pos] != 'E') return;
    }
    ++pos;
    if (s[pos] == '+' || s[pos] == '-') ++pos;
    while (digit(s[pos])) ++pos;
  }
};

template<bool strict>
napi_value scan(napi_env env, napi_callback_info info) {
  size_t argc = 1, length;
  napi_value input;
  if (napi_get_cb_info(env, info, &argc, &input, nullptr, nullptr) != napi_ok || argc != 1 ||
      napi_get_value_string_utf16(env, input, nullptr, 0, &length) != napi_ok) {
    napi_throw_type_error(env, nullptr, "Expected source text");
    return nullptr;
  }
  try {
    std::u16string text(length + 2, 0);
    if (napi_get_value_string_utf16(env, input, text.data(), length + 1, &length) != napi_ok) return nullptr;
    Scanner<strict> lexer(text.data(), static_cast<uint32_t>(length));
    if (!lexer.run()) {
      napi_value fallback;
      napi_get_null(env, &fallback);
      return fallback;
    }
    // One compact array per file, owned by JS. No native pointers outlive the call.
    const auto& data = lexer.spans;
    const size_t bytes = data.size() * sizeof(uint32_t);
    napi_value buffer, result;
    void* dest;
    if (napi_create_arraybuffer(env, bytes, &dest, &buffer) != napi_ok) return nullptr;
    if (bytes) std::memcpy(dest, data.data(), bytes);
    if (napi_create_typedarray(env, napi_uint32_array, data.size(), buffer, 0, &result) != napi_ok) return nullptr;
    return result;
  } catch (const std::exception& ex) {
    napi_throw_error(env, nullptr, ex.what());
    return nullptr;
  }
}
}  // namespace

NAPI_MODULE_INIT() {
  napi_property_descriptor methods[] = {
    {"lua", nullptr, scan<true>, nullptr, nullptr, nullptr, napi_default, nullptr},
    {"luau", nullptr, scan<false>, nullptr, nullptr, nullptr, napi_default, nullptr},
  };
  napi_define_properties(env, exports, 2, methods);
  return exports;
}
