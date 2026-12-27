#include "lua_value.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>

namespace prometheus {
namespace lua {
namespace {

// JavaScript \s plus \v and \f, as used by the reference's string-to-number trim.
bool is_js_space(char16_t c) {
  switch (c) {
    case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x20: case 0xA0: case 0x1680:
    case 0x2028: case 0x2029: case 0x202F: case 0x205F: case 0x3000: case 0xFEFF:
      return true;
    default:
      return c >= 0x2000 && c <= 0x200A;
  }
}

bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_hex(char c) {
  return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

// src/flow.js o.o / l(a): the reference's string-to-number conversion.
std::optional<double> parse_number(const std::u16string& raw) {
  std::size_t begin = 0;
  std::size_t end = raw.size();
  while (begin < end && (is_js_space(raw[begin]) )) ++begin;
  while (end > begin && is_js_space(raw[end - 1])) --end;
  if (begin == end) return std::nullopt;
  std::string text;
  for (std::size_t i = begin; i < end; ++i) {
    if (raw[i] > 0x7F) return std::nullopt;  // the reference regexes accept ASCII only
    text.push_back(static_cast<char>(raw[i]));
  }
  // Hex integers: /^[-+]?0[xX][0-9a-fA-F]+$/ parsed with parseInt(digits, 16).
  std::size_t at = 0;
  bool negative = false;
  if (text[at] == '+' || text[at] == '-') { negative = text[at] == '-'; ++at; }
  if (text.size() >= at + 3 && text[at] == '0' && (text[at + 1] == 'x' || text[at + 1] == 'X')) {
    bool all_hex = text.size() > at + 2;
    for (std::size_t i = at + 2; i < text.size() && all_hex; ++i) all_hex = is_hex(text[i]);
    if (all_hex) {
      const std::string hex = "0x" + text.substr(at + 2);
      const double magnitude = std::strtod(hex.c_str(), nullptr);
      return negative ? -magnitude : magnitude;
    }
  }
  // Decimal: /^[-+]?(\d+\.?\d*|\.\d+)([eE][-+]?\d+)?$/ then Number(text).
  std::size_t p = at;
  std::size_t mantissa_digits = 0;
  while (p < text.size() && is_digit(text[p])) { ++p; ++mantissa_digits; }
  if (p < text.size() && text[p] == '.') {
    ++p;
    while (p < text.size() && is_digit(text[p])) { ++p; ++mantissa_digits; }
  }
  if (mantissa_digits == 0) return std::nullopt;
  if (p < text.size() && (text[p] == 'e' || text[p] == 'E')) {
    ++p;
    if (p < text.size() && (text[p] == '+' || text[p] == '-')) ++p;
    std::size_t exponent_digits = 0;
    while (p < text.size() && is_digit(text[p])) { ++p; ++exponent_digits; }
    if (exponent_digits == 0) return std::nullopt;
  }
  if (p != text.size()) return std::nullopt;
  return std::strtod(text.c_str(), nullptr);
}

// `^` is folded only when both operands are integers and the result is an integer below 2^53.
// Then every correct pow returns the same value as V8's `**`. Other results can differ from
// V8 by an ulp (V8 uses fdlibm's pow), so those expressions are left unfolded; see MIGRATION.md.
std::optional<double> exact_integer_pow(double x, double y) {
  if (std::floor(x) != x || std::floor(y) != y || std::isinf(y)) return std::nullopt;
  const double r = std::pow(x, y);
  if (!(std::floor(r) == r) || std::fabs(r) > 9007199254740992.0) return std::nullopt;
  return r;
}

std::u16string to_u16(const std::string& ascii) {
  return std::u16string(ascii.begin(), ascii.end());
}

}  // namespace

std::optional<Value> literal_value(const js::JN& node) {
  switch (node.kind) {
    case js::JK::Nil: return Value::nil();
    case js::JK::True: return Value::of_bool(true);
    case js::JK::False: return Value::of_bool(false);
    case js::JK::Number: return Value::of_number(node.num);
    case js::JK::String: return Value::of_string(node.str);
    case js::JK::Paren: return node.a ? literal_value(*node.a) : std::nullopt;
    default: return std::nullopt;
  }
}

std::optional<double> to_number(const Value& value) {
  if (value.kind == Value::Kind::Number) return value.number;
  if (value.kind == Value::Kind::String) return parse_number(value.text);
  return std::nullopt;
}

std::optional<std::u16string> number_text(double value) {
  if (std::isnan(value)) return u"nan";
  if (value == HUGE_VAL) return u"inf";
  if (value == -HUGE_VAL) return u"-inf";
  if (std::floor(value) == value && std::fabs(value) < 1e15) {
    // Integers print without a fraction; -0 prints as "0" (String(-0)).
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%.0f", value == 0 ? 0.0 : value);
    return to_u16(buffer);
  }
  return std::nullopt;
}

bool truthy(const Value& value) {
  if (value.kind == Value::Kind::Nil) return false;
  if (value.kind == Value::Kind::Bool) return value.boolean;
  return true;
}

std::optional<bool> truthiness(const js::JN* node) {
  if (!node) return std::nullopt;
  if (node->kind == js::JK::Paren) return truthiness(node->a.get());
  if (node->kind == js::JK::Table || node->kind == js::JK::Function) return true;
  const auto value = literal_value(*node);
  if (!value) return std::nullopt;
  return truthy(*value);
}

std::optional<double> arith(const std::u16string& op, double x, double y) {
  if (op == u"+") return x + y;
  if (op == u"-") return x - y;
  if (op == u"*") return x * y;
  if (op == u"/") return x / y;
  if (op == u"%") return x - std::floor(x / y) * y;
  if (op == u"^") return exact_integer_pow(x, y);
  if (op == u"//") return std::floor(x / y);
  return std::nullopt;
}

namespace {

bool raw_equals(const Value& a, const Value& b) {
  if (a.kind != b.kind) return false;
  switch (a.kind) {
    case Value::Kind::Nil: return true;
    case Value::Kind::Bool: return a.boolean == b.boolean;
    case Value::Kind::Number: return a.number == b.number;
    case Value::Kind::String: return a.text == b.text;
  }
  return false;
}

// Both numbers or both strings; anything else throws in the reference (no metamethods here).
std::optional<bool> ordered(const Value& a, const Value& b, bool or_equal) {
  if (a.kind == Value::Kind::Number && b.kind == Value::Kind::Number) {
    return or_equal ? a.number <= b.number : a.number < b.number;
  }
  if (a.kind == Value::Kind::String && b.kind == Value::Kind::String) {
    return or_equal ? a.text <= b.text : a.text < b.text;
  }
  return std::nullopt;
}

std::optional<std::u16string> concat_text(const Value& value) {
  if (value.kind == Value::Kind::String) return value.text;
  return number_text(value.number);
}

}  // namespace

std::optional<Value> fold_binary(const std::u16string& op, const Value& d, const Value& e) {
  if (op == u"and") return truthy(d) ? e : d;
  if (op == u"or") return truthy(d) ? d : e;
  if (op == u"..") {
    const bool left = d.kind == Value::Kind::String || d.kind == Value::Kind::Number;
    const bool right = e.kind == Value::Kind::String || e.kind == Value::Kind::Number;
    if (!left || !right) return std::nullopt;
    const auto a = concat_text(d);
    const auto b = concat_text(e);
    if (!a || !b) return std::nullopt;
    return Value::of_string(*a + *b);
  }
  if (op == u"==") return Value::of_bool(raw_equals(d, e));
  if (op == u"~=") return Value::of_bool(!raw_equals(d, e));
  if (op == u"<") { const auto r = ordered(d, e, false); return r ? std::optional<Value>(Value::of_bool(*r)) : std::nullopt; }
  if (op == u">") { const auto r = ordered(e, d, false); return r ? std::optional<Value>(Value::of_bool(*r)) : std::nullopt; }
  if (op == u"<=") { const auto r = ordered(d, e, true); return r ? std::optional<Value>(Value::of_bool(*r)) : std::nullopt; }
  if (op == u">=") { const auto r = ordered(e, d, true); return r ? std::optional<Value>(Value::of_bool(*r)) : std::nullopt; }
  // Arithmetic: booleans and nil are rejected before coercion.
  if (d.kind == Value::Kind::Bool || e.kind == Value::Kind::Bool) return std::nullopt;
  if (d.kind == Value::Kind::Nil || e.kind == Value::Kind::Nil) return std::nullopt;
  const auto x = to_number(d);
  const auto y = to_number(e);
  if (!x || !y) return std::nullopt;
  const auto result = arith(op, *x, *y);
  if (!result) return std::nullopt;
  return Value::of_number(*result);
}

std::optional<Value> fold_unary(const std::u16string& op, const Value& c) {
  if (op == u"-") {
    if (c.kind == Value::Kind::Bool || c.kind == Value::Kind::Nil) return std::nullopt;
    const auto x = to_number(c);
    if (!x) return std::nullopt;
    return Value::of_number(-*x);
  }
  if (op == u"not") return Value::of_bool(!truthy(c));
  return std::nullopt;
}

js::NP value_node(const Value& value) {
  switch (value.kind) {
    case Value::Kind::Nil: return std::make_unique<js::JN>(js::JK::Nil);
    case Value::Kind::Bool: return std::make_unique<js::JN>(value.boolean ? js::JK::True : js::JK::False);
    case Value::Kind::Number: {
      auto out = std::make_unique<js::JN>(js::JK::Number);
      out->num = value.number;
      return out;
    }
    case Value::Kind::String: {
      auto out = std::make_unique<js::JN>(js::JK::String);
      out->str = value.text;
      return out;
    }
  }
  return nullptr;
}

}  // namespace lua
}  // namespace prometheus
