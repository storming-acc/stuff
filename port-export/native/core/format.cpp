// Port of the JavaScript unparser in src/flow.js (module "i") together with its
// helpers (module "g": number and string literal formatting, identifier checks,
// operator precedence; module "f": statement grouping and record detection).
// The C++ parser tree is first lowered into a JS-shaped tree (JN), then printed.

#include "format.hpp"
#include "js_ast.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace prometheus {
using namespace js;
namespace {

using S = std::u16string;

// ---------------------------------------------------------------- JS helpers

constexpr std::size_t kLineWidth = 96;  // options.ne
constexpr std::size_t kMinGroup = 4;    // module f: d
constexpr std::size_t kRecordKeys = 4;  // module f: f
constexpr int kUnaryPrec = 11;
constexpr int kAtomPrec = 100;

bool is_space(char16_t c) {
  return c == u' ' || c == u'\t' || c == u'\n' || c == u'\r' || c == 0x0b || c == 0x0c ||
         c == 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 ||
         c == 0x202f || c == 0x205f || c == 0x3000 || c == 0xfeff;
}

S trim_end(const S& s) {
  std::size_t end = s.size();
  while (end > 0 && is_space(s[end - 1])) --end;
  return s.substr(0, end);
}

S trim(const S& s) {
  std::size_t begin = 0;
  while (begin < s.size() && is_space(s[begin])) ++begin;
  return trim_end(s.substr(begin));
}

bool ident_start(char16_t c) { return (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z') || c == u'_'; }
bool ident_part(char16_t c) { return ident_start(c) || (c >= u'0' && c <= u'9'); }
bool digit(char16_t c) { return c >= u'0' && c <= u'9'; }
bool hex_digit(char16_t c) {
  return digit(c) || (c >= u'a' && c <= u'f') || (c >= u'A' && c <= u'F');
}

const std::vector<S> kKeywords = {
    u"and", u"break", u"do", u"else", u"elseif", u"end", u"false", u"for", u"function", u"goto",
    u"if", u"in", u"local", u"nil", u"not", u"or", u"repeat", u"return", u"then", u"true",
    u"until", u"while", u"continue"};

// Module g: y(a). Valid plain identifier that is not a keyword.
bool plain_name(const S& s) {
  if (s.empty() || !ident_start(s[0])) return false;
  for (std::size_t i = 1; i < s.size(); ++i) if (!ident_part(s[i])) return false;
  return std::find(kKeywords.begin(), kKeywords.end(), s) == kKeywords.end();
}

struct Binop {
  const char16_t* op;
  int prec;
  bool right;
};
const Binop kBinary[] = {
    {u"or", 1, false}, {u"and", 2, false}, {u"<", 3, false}, {u">", 3, false}, {u"<=", 3, false},
    {u">=", 3, false}, {u"~=", 3, false}, {u"==", 3, false}, {u"|", 4, false}, {u"~", 5, false},
    {u"&", 6, false}, {u"<<", 7, false}, {u">>", 7, false}, {u"..", 8, true}, {u"+", 9, false},
    {u"-", 9, false}, {u"*", 10, false}, {u"/", 10, false}, {u"//", 10, false}, {u"%", 10, false},
    {u"^", 12, true},
};

const Binop* find_binary(const S& op) {
  for (const auto& entry : kBinary) {
    if (S(entry.op) == op) return &entry;
  }
  return nullptr;
}

bool logical(const S& op) { return op == u"and" || op == u"or"; }

// Module g: String(x) for finite doubles (ECMAScript Number::toString).
S js_to_string(double value) {
  if (value == 0) return u"0";
  char buffer[64];
  auto result = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::scientific);
  std::string text(buffer, result.ptr);
  bool negative = text[0] == '-';
  if (negative) text.erase(0, 1);
  const auto exponent_at = text.find('e');
  const int exponent = std::stoi(text.substr(exponent_at + 1));
  std::string digits;
  for (std::size_t i = 0; i < exponent_at; ++i) if (digit(static_cast<char16_t>(text[i]))) digits.push_back(text[i]);
  while (digits.size() > 1 && digits.back() == '0') digits.pop_back();
  const int k = static_cast<int>(digits.size());
  const int n = exponent + 1;
  std::string out;
  if (k <= n && n <= 21) out = digits + std::string(static_cast<std::size_t>(n - k), '0');
  else if (0 < n && n <= 21) out = digits.substr(0, static_cast<std::size_t>(n)) + "." + digits.substr(static_cast<std::size_t>(n));
  else if (-6 < n && n <= 0) out = "0." + std::string(static_cast<std::size_t>(-n), '0') + digits;
  else {
    const int e = n - 1;
    out = digits.substr(0, 1);
    if (k > 1) out += "." + digits.substr(1);
    out += e < 0 ? "e-" : "e+";
    out += std::to_string(e < 0 ? -e : e);
  }
  S result16;
  if (negative) result16.push_back(u'-');
  for (char c : out) result16.push_back(static_cast<char16_t>(c));
  return result16;
}

// Module g: n(a) (Pt). Numbers print as JavaScript's String, with special cases.
S js_number_text_impl(double value) {
  if (std::isnan(value)) return u"(0 / 0)";
  if (std::isinf(value)) return value > 0 ? u"math.huge" : u"-math.huge";
  if (value == 0) return u"0";
  return js_to_string(value);
}

// Lexer module: parseInt-based hexadecimal float reader (l in module c).
double hex_float(const std::string& text) {
  std::string body = text.substr(2);
  const auto p_at = body.find_first_of("pP");
  std::string mantissa = p_at == std::string::npos ? body : body.substr(0, p_at);
  const std::string exponent = p_at == std::string::npos ? std::string() : body.substr(p_at + 1);
  const auto dot = mantissa.find('.');
  const std::string integral = dot == std::string::npos ? mantissa : mantissa.substr(0, dot);
  const std::string fraction = dot == std::string::npos ? std::string() : mantissa.substr(dot + 1);
  double value = 0;
  if (!integral.empty()) value = std::strtod(("0x" + integral).c_str(), nullptr);
  for (std::size_t i = 0; i < fraction.size(); ++i) {
    value += static_cast<double>(std::stoi(std::string(1, fraction[i]), nullptr, 16)) / std::pow(16.0, static_cast<double>(i + 1));
  }
  if (!exponent.empty()) value *= std::pow(2.0, std::strtod(exponent.c_str(), nullptr));
  return value;
}

std::string ascii(const S& text) {
  std::string out;
  out.reserve(text.size());
  for (char16_t c : text) out.push_back(static_cast<char>(c));
  return out;
}

// Module lexer: Number(text) for decimal literals; hexadecimal literals use the
// Lua reader; binary literals use parseInt.
double number_value(const S& source_text) {
  const std::string text = ascii(source_text);
  if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) return hex_float(text);
  if (text.size() > 2 && text[0] == '0' && (text[1] == 'b' || text[1] == 'B')) {
    double value = 0;
    for (std::size_t i = 2; i < text.size(); ++i) value = value * 2 + (text[i] - '0');
    return value;
  }
  for (char c : text) {
    if (!(digit(static_cast<char16_t>(c)) || c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-')) {
      throw std::runtime_error("malformed number '" + text + "'");
    }
  }
  char* end = nullptr;
  const double value = std::strtod(text.c_str(), &end);
  if (end == text.c_str() || *end != '\0') throw std::runtime_error("malformed number '" + text + "'");
  return value;
}

// Module g: q(a, b). Length of a valid, printable UTF-8 sequence starting at b, else 0.
std::size_t utf8_sequence(const S& a, std::size_t b) {
  auto code = [&](std::size_t i) -> std::uint32_t { return i < a.size() ? a[i] : 0xffffu; };
  auto continuation = [&](std::size_t count) {
    for (std::size_t d = 1; d <= count; ++d) {
      const auto c = code(b + d);
      if (!(c >= 128 && c <= 191)) return false;
    }
    return true;
  };
  const std::uint32_t c = code(b);
  const std::uint32_t d = code(b + 1);
  std::size_t f = 0;
  std::uint32_t g = 0;
  if (c >= 194 && c <= 223 && continuation(1)) {
    f = 2;
    g = ((c & 31) << 6) | (d & 63);
  } else if (c >= 224 && c <= 239 && continuation(2)) {
    f = 3;
    g = ((c & 15) << 12) | ((d & 63) << 6) | (code(b + 2) & 63);
    if (g < 2048 || (g >= 55296 && g <= 57343)) return 0;
  } else if (c >= 240 && c <= 244 && continuation(3)) {
    f = 4;
    g = ((c & 7) << 18) | ((d & 63) << 12) | ((code(b + 2) & 63) << 6) | (code(b + 3) & 63);
    if (g < 65536 || g > 1114111) return 0;
  } else {
    return 0;
  }
  static const std::uint32_t kBlocked[] = {160, 173, 8232, 8233, 65279};
  if (g <= 159 || std::find(std::begin(kBlocked), std::end(kBlocked), g) != std::end(kBlocked)) return 0;
  return f;
}

// Module g: r(a). Double-quoted literal with JavaScript-style escapes.
S quoted_literal(const S& a) {
  S out = u"\"";
  for (std::size_t c = 0; c < a.size(); ++c) {
    const char16_t ch = a[c];
    switch (ch) {
      case u'\n': out += u"\\n"; continue;
      case u'\r': out += u"\\r"; continue;
      case u'\t': out += u"\\t"; continue;
      case u'\\': out += u"\\\\"; continue;
      case u'"': out += u"\\\""; continue;
      default: break;
    }
    if (ch >= 32 && ch <= 126) { out.push_back(ch); continue; }
    if (ch >= 194 && ch <= 244) {
      const std::size_t length = utf8_sequence(a, c);
      if (length) {
        out.append(a, c, length);
        c += length - 1;
        continue;
      }
    }
    const bool next_digit = c + 1 < a.size() && digit(a[c + 1]);
    std::string code = std::to_string(static_cast<unsigned>(ch));
    if (next_digit && code.size() < 3) code.insert(0, 3 - code.size(), '0');
    out += u"\\";
    for (char x : code) out.push_back(static_cast<char16_t>(x));
  }
  return out + u"\"";
}

// Module g: s(a). Eligible for a long bracket literal.
bool long_eligible(const S& a) {
  if (a.find(u'\n') == S::npos || a.find(u"]]") != S::npos) return false;
  if (a.front() == u'\n' || a.back() == u']') return false;
  for (char16_t c : a) {
    if (!((c >= 32 && c <= 126) || c == u'\n' || c == u'\t')) return false;
  }
  return true;
}

// Module g: jt(a) (string literal).
S format_string_literal(const S& value) {
  if (long_eligible(value)) return u"[[\n" + value + u"]]";
  return quoted_literal(value);
}

// Lexer escape decoding (St / Nt). `raw` starts with the opening quote.
S decode_quoted(const S& raw) {
  const char16_t quote = raw[0];
  std::size_t pos = 1;
  S out;
  auto fail = [](const char* message) { throw std::runtime_error(message); };
  auto newline = [&]() {
    if (raw[pos] == u'\r' && pos + 1 < raw.size() && raw[pos + 1] == u'\n') pos += 2;
    else pos += 1;
  };
  for (;;) {
    if (pos >= raw.size()) fail("unterminated string");
    const char16_t c = raw[pos];
    if (c == quote) break;
    if (c == u'\n' || c == u'\r') fail("unterminated string");
    if (c != u'\\') { out.push_back(c); ++pos; continue; }
    ++pos;
    if (pos >= raw.size()) fail("unterminated escape sequence");
    const char16_t e = raw[pos];
    if (e == u'\n' || e == u'\r') { newline(); out.push_back(u'\n'); continue; }
    switch (e) {
      case u'a': out.push_back(0x07); ++pos; continue;
      case u'b': out.push_back(0x08); ++pos; continue;
      case u'f': out.push_back(0x0c); ++pos; continue;
      case u'n': out.push_back(u'\n'); ++pos; continue;
      case u'r': out.push_back(u'\r'); ++pos; continue;
      case u't': out.push_back(u'\t'); ++pos; continue;
      case u'v': out.push_back(0x0b); ++pos; continue;
      case u'\\': case u'"': case u'\'': out.push_back(e); ++pos; continue;
      default: break;
    }
    if (e == u'x' || e == u'X') {
      ++pos;
      std::string hex;
      while (hex.size() < 2 && pos < raw.size() && hex_digit(raw[pos])) hex.push_back(static_cast<char>(raw[pos++]));
      if (hex.empty()) fail("hex digit expected");
      out.push_back(static_cast<char16_t>(std::stoi(hex, nullptr, 16)));
      continue;
    }
    if (e == u'z') {
      ++pos;
      while (pos < raw.size() && is_space(raw[pos])) {
        if (raw[pos] == u'\n' || raw[pos] == u'\r') newline();
        else ++pos;
      }
      continue;
    }
    if (e == u'u') {
      ++pos;
      if (pos >= raw.size() || raw[pos] != u'{') fail("expected '{' after \\u");
      ++pos;
      std::string hex;
      while (pos < raw.size() && hex_digit(raw[pos])) hex.push_back(static_cast<char>(raw[pos++]));
      if (pos >= raw.size() || raw[pos] != u'}') fail("expected '}'");
      ++pos;
      const unsigned long code = std::stoul(hex, nullptr, 16);
      // Module c: utf8Encode returns byte-valued characters.
      if (code < 128) out.push_back(static_cast<char16_t>(code));
      else if (code < 2048) {
        out.push_back(static_cast<char16_t>(192 | (code >> 6)));
        out.push_back(static_cast<char16_t>(128 | (code & 63)));
      } else if (code < 65536) {
        out.push_back(static_cast<char16_t>(224 | (code >> 12)));
        out.push_back(static_cast<char16_t>(128 | ((code >> 6) & 63)));
        out.push_back(static_cast<char16_t>(128 | (code & 63)));
      } else {
        out.push_back(static_cast<char16_t>(240 | (code >> 18)));
        out.push_back(static_cast<char16_t>(128 | ((code >> 12) & 63)));
        out.push_back(static_cast<char16_t>(128 | ((code >> 6) & 63)));
        out.push_back(static_cast<char16_t>(128 | (code & 63)));
      }
      continue;
    }
    if (digit(e)) {
      std::string decimal;
      while (decimal.size() < 3 && pos < raw.size() && digit(raw[pos])) decimal.push_back(static_cast<char>(raw[pos++]));
      const int value = std::stoi(decimal, nullptr, 10);
      if (value > 255) fail("decimal escape out of range");
      out.push_back(static_cast<char16_t>(value));
      continue;
    }
    fail("invalid escape");
  }
  return out;
}

// Long bracket literal (`[==[ ... ]==]`). The first newline is not part of the value.
S decode_long(const S& raw) {
  std::size_t level = 1;
  while (level < raw.size() && raw[level] == u'=') ++level;
  const std::size_t open = level + 1;
  std::size_t begin = open;
  if (begin < raw.size() && raw[begin] == u'\r') ++begin;
  if (begin < raw.size() && raw[begin] == u'\n') ++begin;
  const std::size_t close = raw.size() >= level + 1 ? raw.size() - (level + 1) : begin;
  if (close < begin) return S();
  return raw.substr(begin, close - begin);
}

// ---------------------------------------------------------------- Lowering

NP lower_expression(const Node& node);
NP lower_block(const Node& node);
NP lower_statement(const Node& node);

NP make(JK kind) { return std::make_unique<JN>(kind); }

NP name_node(const Node& node) {
  auto out = make(JK::Name);
  out->str = node.text;
  return out;
}

NP lower_function(const Node& node) {
  if (node.kind != NodeKind::function_expr) throw std::runtime_error("expected function body");
  auto out = make(JK::Function);
  for (std::size_t i = 0; i < node.arity; ++i) {
    const Node& param = *node.children[i];
    if (param.kind == NodeKind::vararg) out->w = true;
    else out->names.push_back(param.text);
  }
  out->a = lower_block(*node.children.back());
  return out;
}

NP lower_expression(const Node& node) {
  switch (node.kind) {
    case NodeKind::name: return name_node(node);
    case NodeKind::number: {
      auto out = make(JK::Number);
      out->num = number_value(node.text);
      return out;
    }
    case NodeKind::string_literal: {
      auto out = make(JK::String);
      if (!node.text.empty() && node.text[0] == u'[') out->str = decode_long(node.text);
      else out->str = decode_quoted(node.text);
      return out;
    }
    case NodeKind::nil_literal: return make(JK::Nil);
    case NodeKind::bool_literal: return make(node.text == u"true" ? JK::True : JK::False);
    case NodeKind::vararg: return make(JK::Vararg);
    case NodeKind::unary: {
      auto out = make(JK::Unary);
      out->str = node.text;
      out->a = lower_expression(*node.children[0]);
      return out;
    }
    case NodeKind::binary: {
      if (node.text == u"if") throw std::runtime_error("if-expression is not supported by the JavaScript parser");
      auto out = make(JK::Binary);
      out->str = node.text;
      out->a = lower_expression(*node.children[0]);
      out->b = lower_expression(*node.children[1]);
      return out;
    }
    case NodeKind::paren: {
      auto out = make(JK::Paren);
      out->a = lower_expression(*node.children[0]);
      return out;
    }
    case NodeKind::index: {
      auto out = make(JK::Index);
      out->a = lower_expression(*node.children[0]);
      out->b = lower_expression(*node.children[1]);
      return out;
    }
    case NodeKind::member: {
      auto out = make(JK::Index);
      out->a = lower_expression(*node.children[0]);
      auto key = make(JK::String);
      key->str = node.children[1]->text;
      out->b = std::move(key);
      return out;
    }
    case NodeKind::call: {
      auto out = make(JK::Call);
      out->a = lower_expression(*node.children[0]);
      for (std::size_t i = 1; i < node.children.size(); ++i) out->list.push_back(lower_expression(*node.children[i]));
      return out;
    }
    case NodeKind::method_call: {
      auto out = make(JK::MethodCall);
      out->a = lower_expression(*node.children[0]);
      out->str = node.children[1]->text;
      for (std::size_t i = 2; i < node.children.size(); ++i) out->list.push_back(lower_expression(*node.children[i]));
      return out;
    }
    case NodeKind::table: {
      auto out = make(JK::Table);
      for (const auto& field : node.children) {
        auto entry = make(JK::Entry);
        if (field->kind == NodeKind::array_field) {
          entry->b = lower_expression(*field->children[0]);
        } else if (field->kind == NodeKind::field && field->text == u"named") {
          entry->ekey = true;
          auto key = make(JK::String);
          key->str = field->children[0]->text;
          entry->a = std::move(key);
          entry->b = lower_expression(*field->children[1]);
        } else if (field->kind == NodeKind::field) {
          entry->ekey = true;
          entry->a = lower_expression(*field->children[0]);
          entry->b = lower_expression(*field->children[1]);
        } else {
          throw std::runtime_error("unsupported table field");
        }
        out->list.push_back(std::move(entry));
      }
      return out;
    }
    case NodeKind::function_expr: return lower_function(node);
    default: throw std::runtime_error("unsupported expression for the JavaScript printer");
  }
}

NP lower_block(const Node& node) {
  if (node.kind != NodeKind::block) throw std::runtime_error("expected block");
  auto out = make(JK::Block);
  for (const auto& child : node.children) out->list.push_back(lower_statement(*child));
  return out;
}

NP lower_statement(const Node& node) {
  switch (node.kind) {
    case NodeKind::local_decl: {
      auto out = make(JK::LocalDeclaration);
      for (std::size_t i = 0; i < node.arity; ++i) out->names.push_back(node.children[i]->text);
      for (std::size_t i = node.arity; i < node.children.size(); ++i) out->list.push_back(lower_expression(*node.children[i]));
      return out;
    }
    case NodeKind::local_function: {
      auto out = make(JK::LocalFunction);
      out->str = node.children[0]->text;
      out->a = lower_function(*node.children[1]);
      return out;
    }
    case NodeKind::function_decl: {
      auto out = make(JK::FunctionDeclaration);
      out->ee = node.text.find(u':') != S::npos;
      const std::size_t names = node.children.size() - 1;
      auto target = name_node(*node.children[0]);
      for (std::size_t i = 1; i < names; ++i) {
        auto index = make(JK::Index);
        index->a = std::move(target);
        auto key = make(JK::String);
        key->str = node.children[i]->text;
        index->b = std::move(key);
        target = std::move(index);
      }
      out->a = std::move(target);
      out->b = lower_function(*node.children.back());
      // src/flow.js parses `function a:b` with an implicit `self` first parameter; the printer drops it.
      if (out->ee) out->b->names.insert(out->b->names.begin(), u"self");
      return out;
    }
    case NodeKind::assignment: {
      auto out = make(JK::Assignment);
      for (std::size_t i = 0; i < node.arity; ++i) out->list.push_back(lower_expression(*node.children[i]));
      if (node.text == u"=" || node.text.empty()) {
        for (std::size_t i = node.arity; i < node.children.size(); ++i) out->list2.push_back(lower_expression(*node.children[i]));
        return out;
      }
      // Compound assignment `x op= e` is printed as `x = x op e` by the JS parser.
      if (node.arity != 1 || node.children.size() != 2) throw std::runtime_error("unsupported compound assignment");
      auto binary = make(JK::Binary);
      binary->str = node.text.substr(0, node.text.size() - 1);
      binary->a = lower_expression(*node.children[0]);
      binary->b = lower_expression(*node.children[1]);
      out->list2.push_back(std::move(binary));
      out->list.clear();
      out->list.push_back(lower_expression(*node.children[0]));
      return out;
    }
    case NodeKind::call_stmt: {
      auto out = make(JK::CallStatement);
      out->a = lower_expression(*node.children[0]);
      return out;
    }
    case NodeKind::return_stmt: {
      auto out = make(JK::Return);
      for (const auto& child : node.children) out->list.push_back(lower_expression(*child));
      return out;
    }
    case NodeKind::break_stmt: return make(JK::Break);
    case NodeKind::continue_stmt: return make(JK::Continue);
    case NodeKind::do_stmt: {
      auto out = make(JK::Do);
      out->a = lower_block(*node.children[0]);
      return out;
    }
    case NodeKind::while_stmt: {
      auto out = make(JK::While);
      out->a = lower_expression(*node.children[0]);
      out->b = lower_block(*node.children[1]);
      return out;
    }
    case NodeKind::repeat_stmt: {
      auto out = make(JK::Repeat);
      out->a = lower_block(*node.children[0]);
      out->b = lower_expression(*node.children[1]);
      return out;
    }
    case NodeKind::if_stmt: {
      auto out = make(JK::If);
      out->a = lower_expression(*node.children[0]);
      out->b = lower_block(*node.children[1]);
      for (std::size_t branch = 1; branch < node.arity; ++branch) {
        out->elifs.emplace_back(lower_expression(*node.children[2 * branch]), lower_block(*node.children[2 * branch + 1]));
      }
      if (node.children.size() > node.arity * 2) out->els = lower_block(*node.children.back());
      return out;
    }
    case NodeKind::numeric_for: {
      auto out = make(JK::NumericFor);
      out->str = node.children[0]->text;
      out->a = lower_expression(*node.children[1]);
      out->b = lower_expression(*node.children[2]);
      if (node.children.size() == 5) out->c = lower_expression(*node.children[3]);
      out->d = lower_block(*node.children.back());
      return out;
    }
    case NodeKind::generic_for: {
      auto out = make(JK::GenericFor);
      for (std::size_t i = 0; i < node.arity; ++i) out->names.push_back(node.children[i]->text);
      for (std::size_t i = node.arity; i + 1 < node.children.size(); ++i) out->list.push_back(lower_expression(*node.children[i]));
      out->a = lower_block(*node.children.back());
      return out;
    }
    default: throw std::runtime_error("unsupported statement for the JavaScript printer");
  }
}

// ---------------------------------------------------------------- Printer

// Module f: groups(statements) returns the group index of each statement.
std::optional<S> chain_head(const JN* node) {
  for (int step = 0; node && step < 1000; ++step) {
    switch (node->kind) {
      case JK::Name: return node->str;
      case JK::Paren: case JK::Index: case JK::Call: case JK::MethodCall: node = node->a.get(); break;
      default: return std::nullopt;
    }
  }
  return std::nullopt;
}

std::optional<S> statement_head(const JN& statement) {
  switch (statement.kind) {
    case JK::LocalDeclaration:
      if (statement.names.empty() || statement.names[0].empty()) return std::nullopt;
      return statement.names[0];
    case JK::LocalFunction: return statement.str;
    case JK::FunctionDeclaration: return chain_head(statement.a.get());
    case JK::Assignment: return statement.list.empty() ? std::nullopt : chain_head(statement.list[0].get());
    case JK::CallStatement: return chain_head(statement.a.get());
    default: return std::nullopt;
  }
}

struct Groups {
  std::vector<std::size_t> index;
  std::vector<std::size_t> sizes;
  std::size_t count = 0;
};

Groups make_groups(const std::vector<NP>& statements) {
  Groups out;
  long current = -1;
  std::optional<S> previous;
  for (std::size_t i = 0; i < statements.size(); ++i) {
    auto head = statement_head(*statements[i]);
    if (i == 0 || !head || !previous || *head != *previous) {
      ++current;
      out.sizes.push_back(0);
    }
    out.index.push_back(static_cast<std::size_t>(current));
    out.sizes[static_cast<std::size_t>(current)] += 1;
    previous = head;
  }
  out.count = out.index.size();
  return out;
}

bool separates(const Groups& groups, std::size_t at, bool multi, bool previous_multi) {
  if (at == 0) return false;
  if (multi || previous_multi) return true;
  if (groups.count < kMinGroup) return false;
  const auto f = groups.index[at];
  const auto g = groups.index[at - 1];
  if (f == g) return false;
  return groups.sizes[f] >= 2 || groups.sizes[g] >= 2;
}

bool record_entries(const std::vector<NP>& entries) {
  std::size_t keys = 0;
  for (const auto& entry : entries) if (entry->ekey) ++keys;
  return keys >= kRecordKeys;
}

struct Item {
  S text;
  bool alone;
};

class Printer {
 public:
  Printer() = default;

  int depth = 0;
  std::vector<S> lines;
  S tail;
  std::size_t column = 0;
  bool tight = false;

  static S indent_for(int levels) { return S(static_cast<std::size_t>(levels) * 2, u' '); }

  void push(const S& text) {
    lines.push_back(text.empty() ? S() : indent_for(depth) + text);
    if (!text.empty()) tail = last_token(text);
  }

  static S last_token(const S& text) {
    const S value = trim_end(text);
    if (value.empty()) return S();
    const auto last = value.size() - 1;
    if (!ident_part(value[last])) return value.substr(last, 1);
    std::size_t begin = last;
    while (begin > 0 && ident_part(value[begin - 1])) --begin;
    return value.substr(begin);
  }

  bool continues() const {
    if (lines.empty()) return false;
    return !(tail == u"do" || tail == u"then" || tail == u"else" || tail == u"repeat" || tail == u";" || tail == u":");
  }

  template <class F>
  S from(std::size_t at, F body) {
    const auto saved = column;
    column = at;
    S result = body();
    column = saved;
    return result;
  }

  template <class F>
  S after(const S& prefix, F body) {
    return prefix + from(column + prefix.size(), body);
  }

  template <class F>
  S packed(F body) {
    const bool saved = tight;
    tight = true;
    S result = body();
    tight = saved;
    return result;
  }

  bool fits(const S& text) const {
    return text.find(u'\n') == S::npos && column + text.size() <= kLineWidth;
  }

  Printer inner() const {
    Printer child;
    child.tight = tight;
    child.depth = depth + 1;
    child.column = 2 * static_cast<std::size_t>(child.depth);
    return child;
  }

  template <class F>
  void indented(F body) {
    ++depth;
    body();
    --depth;
  }

  S wrap(const S& prefix, const std::vector<S>& items) {
    S line = prefix;
    for (std::size_t i = 0; i < items.size(); ++i) {
      if (i) line += u", ";
      line += items[i];
    }
    if (fits(line)) return line;
    const S break_indent = indent_for(depth + 1);
    std::vector<S> rows;
    S current = trim_end(prefix);
    std::size_t width = column;
    for (std::size_t i = 0; i < items.size(); ++i) {
      const S piece = i + 1 == items.size() ? items[i] : items[i] + u",";
      const S candidate = current.empty() ? piece : current + u" " + piece;
      if (width + candidate.size() <= kLineWidth) {
        current = candidate;
      } else {
        rows.push_back(current);
        current = piece;
        width = break_indent.size();
      }
    }
    rows.push_back(current);
    S out;
    for (std::size_t i = 0; i < rows.size(); ++i) {
      if (i) out += u"\n" + break_indent;
      out += rows[i];
    }
    return out;
  }

  void block(const JN* node) {
    if (!node || node->kind != JK::Block) return;
    const auto& statements = node->list;
    const Groups groups = make_groups(statements);
    bool previous_multi = false;
    for (std::size_t i = 0; i < statements.size(); ++i) {
      const std::size_t start = lines.size();
      statement(*statements[i]);
      const std::size_t produced = lines.size() - start;
      const bool multi = produced > 1 || (produced == 1 && lines[start].find(u'\n') != S::npos);
      if (separates(groups, i, multi, previous_multi)) lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(start), S());
      previous_multi = multi;
    }
  }

  void statement(const JN& node) {
    column = 2 * static_cast<std::size_t>(depth);
    switch (node.kind) {
      case JK::LocalDeclaration: {
        S names;
        for (std::size_t i = 0; i < node.names.size(); ++i) {
          if (i) names += u", ";
          names += node.names[i];
        }
        if (node.list.empty()) push(wrap(u"local ", node.names));
        else push(after(u"local " + names + u" = ", [&] { return expressions(node.list); }));
        return;
      }
      case JK::LocalFunction:
        xn(u"local function " + node.str, node.a.get(), false);
        return;
      case JK::FunctionDeclaration: {
        const S target = method_target(node.a.get(), node.ee);
        xn(u"function " + target, node.b.get(), node.ee);
        return;
      }
      case JK::Assignment: {
        const S text = after(expressions(node.list) + u" = ", [&] { return expressions(node.list2); });
        push(text.size() >= 1 && text[0] == u'(' && continues() ? u";" + text : text);
        return;
      }
      case JK::CallStatement: {
        const S text = expression(node.a.get());
        push(text.size() >= 1 && text[0] == u'(' && continues() ? u";" + text : text);
        return;
      }
      case JK::Return:
        if (node.list.empty()) push(u"return");
        else push(after(u"return ", [&] { return expressions(node.list); }));
        return;
      case JK::Break: push(u"break"); return;
      case JK::Continue: push(u"continue"); return;
      case JK::Goto: push(u"goto " + node.str); return;
      case JK::Label: push(u"::" + node.str + u"::"); return;
      case JK::Do:
        push(u"do");
        indented([&] { block(node.a.get()); });
        push(u"end");
        return;
      case JK::While:
        push(after(u"while ", [&] { return expression(node.a.get()); }) + u" do");
        indented([&] { block(node.b.get()); });
        push(u"end");
        return;
      case JK::Repeat:
        push(u"repeat");
        indented([&] { block(node.a.get()); });
        push(after(u"until ", [&] { return expression(node.b.get()); }));
        return;
      case JK::If: conditional(node); return;
      case JK::NumericFor: {
        std::vector<const JN*> bounds = {node.a.get(), node.b.get()};
        if (node.c) bounds.push_back(node.c.get());
        push(after(u"for " + node.str + u" = ", [&] { return expression_list(bounds); }) + u" do");
        indented([&] { block(node.d.get()); });
        push(u"end");
        return;
      }
      case JK::GenericFor: {
        S variables;
        for (std::size_t i = 0; i < node.names.size(); ++i) {
          if (i) variables += u", ";
          variables += node.names[i];
        }
        push(after(u"for " + variables + u" in ", [&] { return expressions(node.list); }) + u" do");
        indented([&] { block(node.a.get()); });
        push(u"end");
        return;
      }
      default:
        push(u"--[[ unsupported statement ]]");
        return;
    }
  }

  void conditional(const JN& node) {
    push(after(u"if ", [&] { return expression(node.a.get()); }) + u" then");
    indented([&] { block(node.b.get()); });
    for (const auto& branch : node.elifs) {
      push(after(u"elseif ", [&] { return expression(branch.first.get()); }) + u" then");
      indented([&] { block(branch.second.get()); });
    }
    if (node.els) {
      push(u"else");
      indented([&] { block(node.els.get()); });
    }
    push(u"end");
  }

  S method_target(const JN* target, bool method) {
    if (!target || target->kind != JK::Index) return expression(target);
    const JN* key = target->b.get();
    if (method && key && key->kind == JK::String && plain_name(key->str)) {
      return expression(target->a.get()) + u":" + key->str;
    }
    return expression(target);
  }

  void xn(const S& prefix, const JN* fn, bool method) {
    std::vector<S> params = fn->names;
    if (method && !params.empty() && params[0] == u"self") params.erase(params.begin());
    if (fn->w) params.push_back(u"...");
    S head = prefix + u"(";
    for (std::size_t i = 0; i < params.size(); ++i) {
      if (i) head += u", ";
      head += params[i];
    }
    push(head + u")");
    indented([&] { block(fn->a.get()); });
    push(u"end");
  }

  S expressions(const std::vector<NP>& list) {
    S out;
    for (std::size_t i = 0; i < list.size(); ++i) {
      if (i) out += u", ";
      out += expression(list[i].get());
    }
    return out;
  }

  S expression_list(const std::vector<const JN*>& list) {
    S out;
    for (std::size_t i = 0; i < list.size(); ++i) {
      if (i) out += u", ";
      out += expression(list[i]);
    }
    return out;
  }

  static bool call_like(const JN* node) {
    return node && node->kind == JK::Paren && node->a && (node->a->kind == JK::Call || node->a->kind == JK::MethodCall || node->a->kind == JK::Vararg);
  }

  static int precedence(const JN* node) {
    if (node->kind == JK::Paren) {
      if (call_like(node)) return kAtomPrec;
      return precedence(node->a ? node->a.get() : node);
    }
    if (node->kind == JK::Binary) {
      const Binop* entry = find_binary(node->str);
      return entry ? entry->prec : 0;
    }
    return node->kind == JK::Unary ? kUnaryPrec : kAtomPrec;
  }

  S operand(const JN* node, int prec, const char* side, const char* parent_side, const char* parent_assoc_unused = nullptr) {
    (void)parent_assoc_unused;
    S text = expression(node);
    const int own = precedence(node);
    const JN* inner_node = node;
    while (inner_node->kind == JK::Paren && !call_like(inner_node)) inner_node = inner_node->a.get();
    bool wrap_it = own < prec;
    if (own == prec && inner_node->kind == JK::Binary && !logical(inner_node->str)) {
      if (std::string(side) == "left" && std::string(parent_side) == "right") wrap_it = true;
      if (std::string(side) == "right" && std::string(parent_side) == "left") wrap_it = true;
    }
    return wrap_it ? u"(" + text + u")" : text;
  }

  void chain(const JN* node, const S& op, bool right_assoc_flag, std::vector<const JN*>& out, bool assoc_is_right) {
    (void)right_assoc_flag;
    const JN* current = node;
    while (current->kind == JK::Paren && !call_like(current)) current = current->a.get();
    if (current->kind != JK::Binary || current->str != op) {
      out.push_back(node);
      return;
    }
    const bool logic = logical(op);
    if (logic || !assoc_is_right) chain(current->a.get(), op, false, out, assoc_is_right);
    else out.push_back(current->a.get());
    if (logic || assoc_is_right) chain(current->b.get(), op, false, out, assoc_is_right);
    else out.push_back(current->b.get());
  }

  // Module i: operands(). `indent_col` gives the column of each operand (spread layout).
  std::vector<S> operands(Printer& target, const std::vector<const JN*>& items, int prec, bool right, bool use_columns, std::size_t first_col, std::size_t other_col) {
    std::vector<S> out;
    const std::size_t last = items.size() - 1;
    for (std::size_t i = 0; i < items.size(); ++i) {
      const bool left = right ? i != last : i == 0;
      const char* side = left ? "left" : "right";
      const char* assoc = right ? "right" : "left";
      if (use_columns) {
        const std::size_t at = i == 0 ? first_col : other_col;
        out.push_back(target.from(at, [&] { return target.operand(items[i], prec, side, assoc); }));
      } else {
        out.push_back(target.operand(items[i], prec, side, assoc));
      }
    }
    return out;
  }

  S binary(const JN& node) {
    const Binop* entry = find_binary(node.str);
    const int prec = entry ? entry->prec : 0;
    const bool right = entry ? entry->right : false;
    std::vector<const JN*> items;
    chain(&node, node.str, right, items, right);
    const S op = node.str;
    const S joined = packed([&] {
      auto parts = operands(*this, items, prec, right, false, 0, 0);
      S out;
      for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i) out += u" " + op + u" ";
        out += parts[i];
      }
      return out;
    });
    if (tight || joined.find(u'\n') != S::npos || fits(joined)) return joined;
    return spread(items, op, prec, right);
  }

  S spread(const std::vector<const JN*>& items, const S& op, int prec, bool right) {
    Printer child = inner();
    const S child_indent = indent_for(child.depth);
    const S prefix = op + u" ";
    auto parts = operands(child, items, prec, right, true, column, child_indent.size() + prefix.size());
    for (std::size_t i = 1; i < parts.size(); ++i) parts[i] = prefix + parts[i];
    bool multi = false;
    for (const auto& part : parts) if (part.find(u'\n') != S::npos) multi = true;
    std::vector<S> rows;
    S current = parts[0];
    std::size_t width = column;
    for (std::size_t i = 1; i < parts.size(); ++i) {
      const S candidate = current + u" " + parts[i];
      if (!multi && width + candidate.size() <= kLineWidth) {
        current = candidate;
      } else {
        rows.push_back(current);
        current = parts[i];
        width = child_indent.size();
      }
    }
    rows.push_back(current);
    S out;
    for (std::size_t i = 0; i < rows.size(); ++i) {
      if (i) out += u"\n" + child_indent;
      out += rows[i];
    }
    return out;
  }

  S unary(const JN& node) {
    const S inner_text = operand(node.a.get(), kUnaryPrec, "right", "right");
    if (node.str == u"not") return u"not " + inner_text;
    const S gap = node.str == u"-" && !inner_text.empty() && inner_text[0] == u'-' ? u" " : u"";
    return node.str + gap + inner_text;
  }

  S prefix(const JN* node) {
    if (node->kind == JK::Paren) {
      const JN* inner_node = node->a.get();
      if (inner_node && (inner_node->kind == JK::Name || inner_node->kind == JK::Index)) return prefix(inner_node);
      return u"(" + expression(inner_node) + u")";
    }
    const S text = expression(node);
    const bool atom = node->kind == JK::Name || node->kind == JK::Index || node->kind == JK::Call ||
                      node->kind == JK::MethodCall || node->kind == JK::Paren;
    return atom ? text : u"(" + text + u")";
  }

  S index_expr(const JN& node) {
    const JN* key = node.b.get();
    if (key && key->kind == JK::String && plain_name(key->str)) return prefix(node.a.get()) + u"." + key->str;
    return prefix(node.a.get()) + u"[" + expression(key) + u"]";
  }

  S arguments(const std::vector<NP>& args) {
    if (args.empty()) return u"()";
    const S flat = u"(" + expressions(args) + u")";
    if (args.size() < 2 || flat.find(u'\n') != S::npos || fits(flat)) return flat;
    if (S hugged = hug(args); !hugged.empty()) return hugged;
    Printer child = inner();
    const S child_indent = indent_for(child.depth);
    std::vector<Item> items;
    for (const auto& arg : args) items.push_back({child.expression(arg.get()), false});
    const S own_indent = indent_for(depth);
    return u"(\n" + join_lines(filled(items, child_indent, u"")) + u"\n" + own_indent + u")";
  }

  S hug(const std::vector<NP>& args) {
    const JN* last = args.back().get();
    if (last->kind != JK::Table && last->kind != JK::Function) return S();
    S head = u"(";
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
      if (i) head += u", ";
      head += expression(args[i].get());
    }
    head += u", ";
    const std::size_t at = column + head.size();
    if (head.find(u'\n') != S::npos || at > kLineWidth) return S();
    const S tail_text = from(at, [&] { return expression(last); });
    return head + tail_text + u")";
  }

  static S join_lines(const std::vector<S>& rows) {
    S out;
    for (std::size_t i = 0; i < rows.size(); ++i) {
      if (i) out += u"\n";
      out += rows[i];
    }
    return out;
  }

  std::vector<S> filled(const std::vector<Item>& items, const S& indent_text, const S& separator) {
    std::vector<S> rows;
    S pending;
    auto flush = [&] {
      if (!pending.empty()) rows.push_back(pending);
      pending.clear();
    };
    for (std::size_t i = 0; i < items.size(); ++i) {
      const S suffix = i + 1 == items.size() ? separator : u",";
      const S piece = indent_text + items[i].text + suffix;
      const S joined = pending.empty() ? piece : pending + u" " + items[i].text + suffix;
      if (items[i].alone) {
        flush();
        rows.push_back(piece);
      } else if (!pending.empty() && joined.size() > kLineWidth) {
        flush();
        pending = piece;
      } else {
        pending = joined;
      }
    }
    flush();
    return rows;
  }

  S function_expr(const JN& node) {
    std::vector<S> params = node.names;
    if (node.w) params.push_back(u"...");
    S head = u"function(";
    for (std::size_t i = 0; i < params.size(); ++i) {
      if (i) head += u", ";
      head += params[i];
    }
    head += u")";
    Printer child = inner();
    child.block(node.a.get());
    if (child.lines.size() < 2) {
      const S body = child.lines.empty() ? S() : trim(child.lines[0]);
      const S single = body.empty() ? head + u" end" : head + u" " + body + u" end";
      if (fits(single)) return single;
    }
    const S own_indent = indent_for(depth);
    S out = head;
    if (!child.lines.empty()) out += u"\n" + join_lines(child.lines);
    return out + u"\n" + own_indent + u"end";
  }

  S table(const JN& node) {
    const auto& entries = node.list;
    if (entries.empty()) return u"{}";
    S flat = u"{ ";
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if (i) flat += u", ";
      flat += entry(*entries[i], false);
    }
    flat += u" }";
    if (!record_entries(entries) && fits(flat)) return flat;
    Printer child = inner();
    std::vector<Item> items;
    for (const auto& item : entries) {
      S text = child.entry(*item, true);
      const bool alone = item->ekey || text.find(u'\n') != S::npos;
      items.push_back({text, alone});
    }
    const S child_indent = indent_for(child.depth);
    const S own_indent = indent_for(depth);
    return u"{\n" + join_lines(filled(items, child_indent, u",")) + u"\n" + own_indent + u"}";
  }

  S entry(const JN& node, bool) {
    if (!node.ekey) return expression(node.b.get());
    const JN* key = node.a.get();
    const S prefix = key->kind == JK::String && plain_name(key->str) ? key->str + u" = " : u"[" + expression(key) + u"] = ";
    return after(prefix, [&] { return expression(node.b.get()); });
  }

  S expression(const JN* node) {
    if (!node) return u"nil";
    switch (node->kind) {
      case JK::Nil: return u"nil";
      case JK::True: return u"true";
      case JK::False: return u"false";
      case JK::Vararg: return u"...";
      case JK::Number: return js_number_text_impl(node->num);
      case JK::String: return format_string_literal(node->str);
      case JK::Name: return node->str;
      case JK::Function: return function_expr(*node);
      case JK::Table: return table(*node);
      case JK::Binary: return binary(*node);
      case JK::Unary: return unary(*node);
      case JK::Index: return index_expr(*node);
      case JK::Call: {
        const S head = prefix(node->a.get());
        return head + from(column + head.size(), [&] { return arguments(node->list); });
      }
      case JK::MethodCall: {
        const S head = prefix(node->a.get()) + u":" + node->str;
        return head + from(column + head.size(), [&] { return arguments(node->list); });
      }
      case JK::Paren:
        if (call_like(node)) return u"(" + expression(node->a.get()) + u")";
        return expression(node->a.get());
      default:
        return u"nil";
    }
  }

  S to_text() const {
    S joined = join_lines(lines);
    while (!joined.empty() && is_space(joined.back())) joined.pop_back();
    return joined + u"\n";
  }
};

}  // namespace

std::u16string js_number_text(double value) { return js_number_text_impl(value); }
std::u16string js_string_literal(std::u16string_view value) { return format_string_literal(S(value)); }
double js_number_value(std::u16string_view text) { return number_value(S(text)); }

std::u16string unparse_js_tree(const Node& chunk, std::u16string_view) {
  if (chunk.kind != NodeKind::chunk || chunk.children.empty()) throw std::runtime_error("expected chunk");
  const NP block = lower_block(*chunk.children.front());
  Printer printer;
  printer.block(block.get());
  return printer.to_text();
}

std::u16string unparse_js(std::u16string_view source) {
  const auto result = parse(source);
  return unparse_js_tree(*result.root, source);
}

namespace js {
NP lower_block_public(const Node& node) { return lower_block(node); }
bool plain_identifier_public(const S& s) { return plain_name(s); }
std::u16string unparse_block_public(const JN& block) {
  Printer printer;
  printer.block(&block);
  return printer.to_text();
}
}  // namespace js

}  // namespace prometheus
