#include "optimizer.hpp"

#include "cfg.hpp"
#include "dataflow.hpp"
#include "resolver.hpp"

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <string>
#include <system_error>
#include <utility>

namespace prometheus {
namespace {
struct Value {
  enum class Kind { unknown, number, boolean, nil } kind = Kind::unknown;
  double number = 0;
  bool boolean = false;
};
Value number(double n) { return {Value::Kind::number, n, false}; }
Value boolean(bool b) { return {Value::Kind::boolean, 0, b}; }
Value nil() { return {Value::Kind::nil, 0, false}; }
Value unknown() { return {}; }
bool truthy(const Value& v, bool& result) {
  if (v.kind == Value::Kind::boolean) { result = v.boolean; return true; }
  if (v.kind == Value::Kind::nil) { result = false; return true; }
  if (v.kind == Value::Kind::number) { result = true; return true; } // In Lua, 0 is truthy.
  return false;
}
Value evaluate(const Node& node) {
  switch (node.kind) {
    case NodeKind::nil_literal: return nil();
    case NodeKind::bool_literal: return boolean(node.text == u"true");
    case NodeKind::number: {
      std::string text;
      for (auto c : node.text) { if (c > 0x7f) return unknown(); text.push_back(static_cast<char>(c)); }
      char* end = nullptr;
      const double parsed = std::strtod(text.c_str(), &end);
      return end != text.c_str() && end && *end == '\0' && std::isfinite(parsed) ? number(parsed) : unknown();
    }
    case NodeKind::paren: case NodeKind::type_cast:
      return node.children.empty() ? unknown() : evaluate(*node.children[0]);
    case NodeKind::unary: {
      if (node.children.empty()) return unknown();
      const auto value = evaluate(*node.children[0]);
      if (node.text == u"-") return value.kind == Value::Kind::number ? number(-value.number) : unknown();
      if (node.text == u"not") { bool b; return truthy(value, b) ? boolean(!b) : unknown(); }
      return unknown();
    }
    case NodeKind::binary: {
      if (node.children.size() < 2) return unknown();
      const auto left = evaluate(*node.children[0]);
      if (node.text == u"and" || node.text == u"or") {
        bool b;
        if (!truthy(left, b)) return unknown();
        if ((node.text == u"and" && !b) || (node.text == u"or" && b)) return left;
        return evaluate(*node.children[1]);
      }
      const auto right = evaluate(*node.children[1]);
      if (left.kind == Value::Kind::number && right.kind == Value::Kind::number) {
        const auto a = left.number, b = right.number;
        if (node.text == u"+") return number(a + b);
        if (node.text == u"-") return number(a - b);
        if (node.text == u"*") return number(a * b);
        if (node.text == u"/" && b != 0) return number(a / b);
        if (node.text == u"//" && b != 0) return number(std::floor(a / b));
        if (node.text == u"%" && b != 0) return number(a - std::floor(a / b) * b);
        if (node.text == u"^") return number(std::pow(a, b));
        if (node.text == u"==") return boolean(a == b);
        if (node.text == u"~=") return boolean(a != b);
        if (node.text == u"<") return boolean(a < b);
        if (node.text == u">") return boolean(a > b);
        if (node.text == u"<=") return boolean(a <= b);
        if (node.text == u">=") return boolean(a >= b);
      }
      if (node.text == u"==" || node.text == u"~=") {
        bool equal = left.kind == right.kind && (left.kind == Value::Kind::nil ||
            (left.kind == Value::Kind::boolean && left.boolean == right.boolean));
        if (left.kind == Value::Kind::unknown || right.kind == Value::Kind::unknown) return unknown();
        return boolean(node.text == u"==" ? equal : !equal);
      }
      return unknown();
    }
    default: return unknown();
  }
}
std::u16string number_text(double value) {
  if (value == 0) return u"0";
  char buffer[64];
  auto result = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::general, 15);
  if (result.ec != std::errc{}) return u"0";
  std::u16string text;
  for (auto p = buffer; p != result.ptr; ++p) text.push_back(static_cast<unsigned char>(*p));
  return text;
}
void replace(Node& target, Node& source) {
  const auto begin = target.begin, end = target.end;
  target.kind = source.kind;
  target.text = std::move(source.text);
  target.arity = source.arity;
  target.children = std::move(source.children);
  target.binding_id = source.binding_id;
  target.scope_id = source.scope_id;
  target.begin = begin;
  target.end = end;
}
Node value_node(const Value& value) {
  Node node;
  if (value.kind == Value::Kind::number) { node.kind = NodeKind::number; node.text = number_text(value.number); }
  else if (value.kind == Value::Kind::boolean) { node.kind = NodeKind::bool_literal; node.text = value.boolean ? u"true" : u"false"; }
  else { node.kind = NodeKind::nil_literal; node.text = u"nil"; }
  return node;
}
void fold(Node& node, OptimizationStats& stats) {
  for (auto& child : node.children) fold(*child, stats);
  if (node.kind == NodeKind::if_expr) {
    for (std::size_t i = 0; i + 1 < node.children.size(); i += 2) {
      bool condition;
      if (!truthy(evaluate(*node.children[i]), condition)) return;
      if (condition) { replace(node, *node.children[i + 1]); ++stats.folded_expressions; return; }
    }
    if (node.children.size() % 2) { replace(node, *node.children.back()); ++stats.folded_expressions; }
    return;
  }
  if (node.kind == NodeKind::unary || node.kind == NodeKind::binary) {
    const auto value = evaluate(node);
    if (value.kind != Value::Kind::unknown) {
      auto folded = value_node(value);
      replace(node, folded);
      ++stats.folded_expressions;
    }
  }
}
std::unique_ptr<Node> do_block(std::unique_ptr<Node> chosen, const Node& original) {
  if (!chosen || chosen->children.empty()) return nullptr;
  auto wrapper = std::make_unique<Node>();
  wrapper->kind = NodeKind::do_stmt;
  wrapper->begin = original.begin;
  wrapper->end = original.end;
  wrapper->children.push_back(std::move(chosen));
  return wrapper;
}
void substitute_expression(Node& node, const std::vector<AbstractValue>& state) {
  if (node.kind == NodeKind::name) {
    if (node.binding_id >= state.size() || state[node.binding_id].kind == ValueKind::unknown) return;
    Node replacement;
    const auto& value = state[node.binding_id];
    if (value.kind == ValueKind::number) { replacement.kind = NodeKind::number; replacement.text = number_text(value.number); }
    else if (value.kind == ValueKind::boolean) { replacement.kind = NodeKind::bool_literal; replacement.text = value.boolean ? u"true" : u"false"; }
    else { replacement.kind = NodeKind::nil_literal; replacement.text = u"nil"; }
    replace(node, replacement);
    return;
  }
  if (node.kind == NodeKind::function_expr) return; // Separate function CFG, captures need effect analysis.
  if (node.kind == NodeKind::member) {
    if (!node.children.empty()) substitute_expression(*node.children[0], state);
    return;
  }
  if (node.kind == NodeKind::field && node.children.size() > 1) {
    if (node.text != u"named") substitute_expression(*node.children[0], state);
    substitute_expression(*node.children[1], state);
    return;
  }
  for (auto& child : node.children) substitute_expression(*child, state);
}
void substitute_target(Node& node, const std::vector<AbstractValue>& state) {
  if (node.kind == NodeKind::name) return;
  substitute_expression(node, state);
}
void substitute_statement(Node& node, const std::vector<AbstractValue>& state) {
  switch (node.kind) {
    case NodeKind::local_decl:
      for (std::size_t i = node.arity; i < node.children.size(); ++i) substitute_expression(*node.children[i], state);
      return;
    case NodeKind::assignment:
      for (std::size_t i = 0; i < node.arity; ++i) substitute_target(*node.children[i], state);
      for (std::size_t i = node.arity; i < node.children.size(); ++i) substitute_expression(*node.children[i], state);
      return;
    case NodeKind::numeric_for:
      for (std::size_t i = 1; i + 1 < node.children.size(); ++i) substitute_expression(*node.children[i], state);
      return;
    case NodeKind::generic_for:
      for (std::size_t i = node.arity; i + 1 < node.children.size(); ++i) substitute_expression(*node.children[i], state);
      return;
    case NodeKind::local_function: case NodeKind::function_decl:
      return;
    default:
      substitute_expression(node, state);
      return;
  }
}
void optimize_block(Node& block, OptimizationStats& stats) {
  std::vector<std::unique_ptr<Node>> output;
  output.reserve(block.children.size());
  for (auto& slot : block.children) {
    auto& stmt = *slot;
    for (auto& child : stmt.children) fold(*child, stats);
    if (stmt.kind == NodeKind::while_stmt && !stmt.children.empty()) {
      bool condition;
      if (truthy(evaluate(*stmt.children[0]), condition) && !condition) { ++stats.removed_loops; continue; }
      if (stmt.children.size() > 1) optimize_block(*stmt.children[1], stats);
    } else if (stmt.kind == NodeKind::if_stmt) {
      for (std::size_t i = 1; i < stmt.children.size(); i += 2) optimize_block(*stmt.children[i], stats);
      if (stmt.children.size() > stmt.arity * 2) optimize_block(*stmt.children.back(), stats);
      bool selected = false, unknown_condition = false;
      std::unique_ptr<Node> chosen;
      for (std::size_t branch = 0; branch < stmt.arity; ++branch) {
        bool condition;
        if (!truthy(evaluate(*stmt.children[2 * branch]), condition)) { unknown_condition = true; break; }
        if (condition) { chosen = std::move(stmt.children[2 * branch + 1]); selected = true; break; }
      }
      if (!unknown_condition && !selected && stmt.children.size() > stmt.arity * 2) {
        chosen = std::move(stmt.children.back()); selected = true;
      }
      if (!unknown_condition) {
        auto replacement = do_block(std::move(chosen), stmt);
        if (replacement) output.push_back(std::move(replacement));
        ++stats.removed_branches;
        continue;
      }
    } else {
      for (auto& child : stmt.children) {
        if (child->kind == NodeKind::block) optimize_block(*child, stats);
        else if (child->kind == NodeKind::function_expr && !child->children.empty()) optimize_block(*child->children.back(), stats);
      }
    }
    output.push_back(std::move(slot));
  }
  block.children = std::move(output);
}
}  // namespace

OptimizationStats optimize(Node& root) {
  OptimizationStats stats;
  auto resolution = resolve(root);
  const auto cfg = build_cfg(root);
  const auto values = constant_propagation(cfg, resolution);
  for (const auto& block : cfg.blocks) {
    if (!block.statement || !values.reachable[block.id]) continue;
    substitute_statement(*block.statement, values.in[block.id]);
  }
  Node* body = &root;
  if (root.kind == NodeKind::chunk && !root.children.empty()) body = root.children.front().get();
  if (body->kind == NodeKind::block) optimize_block(*body, stats);
  else fold(*body, stats);
  return stats;
}
}  // namespace prometheus
