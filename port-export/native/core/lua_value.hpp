#pragma once

// Lua value semantics used by the constant-folding and optimizer passes. Ported from the
// runtime module of src/flow.js (module `p`, value helpers in `o`, and number formatting).
// Operations that throw in the JavaScript reference return std::nullopt.

#include "js_ast.hpp"

#include <optional>
#include <string>

namespace prometheus {
namespace lua {

struct Value {
  enum class Kind { Nil, Bool, Number, String };
  Kind kind = Kind::Nil;
  bool boolean = false;
  double number = 0;
  std::u16string text;

  static Value nil() { return Value{}; }
  static Value of_bool(bool b) { Value v; v.kind = Kind::Bool; v.boolean = b; return v; }
  static Value of_number(double n) { Value v; v.kind = Kind::Number; v.number = n; return v; }
  static Value of_string(std::u16string s) { Value v; v.kind = Kind::String; v.text = std::move(s); return v; }
};

// src/flow.js q.j: the value of a literal node, or nullopt when the node is not a literal.
std::optional<Value> literal_value(const js::JN& node);
// src/flow.js q.m / o.m: Lua string/number coercion. nullopt for non-coercible values.
std::optional<double> to_number(const Value& value);
// src/flow.js o.re / sr: number to string. Integers below 1e15, nan and infinities only;
// other numbers throw in the reference (missing float formatter), so nullopt.
std::optional<std::u16string> number_text(double value);
bool truthy(const Value& value);
// src/flow.js truthiness(): true/false for literal-like nodes, nullopt when unknown.
std::optional<bool> truthiness(const js::JN* node);
// src/flow.js p.arith with the fold's operators (+ - * / % ^ //). nullopt on failure.
std::optional<double> arith(const std::u16string& op, double x, double y);
// src/flow.js q's binary folder (`ur`): nullopt where the reference returns null.
std::optional<Value> fold_binary(const std::u16string& op, const Value& d, const Value& e);
// src/flow.js q's unary folder (`lr`): nullopt where the reference returns null.
std::optional<Value> fold_unary(const std::u16string& op, const Value& c);
// Builds the literal node for a value (src/flow.js q.m).
js::NP value_node(const Value& value);

}  // namespace lua
}  // namespace prometheus
