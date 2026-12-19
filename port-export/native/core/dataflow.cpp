#include "dataflow.hpp"

#include <cmath>
#include <limits>
#include <string>

namespace prometheus {
bool AbstractValue::operator==(const AbstractValue& other) const {
  if (kind != other.kind) return false;
  switch (kind) {
    case ValueKind::number: return number == other.number;
    case ValueKind::boolean: return boolean == other.boolean;
    default: return true;
  }
}

namespace {
using State = std::vector<AbstractValue>;
constexpr std::size_t none = static_cast<std::size_t>(-1);

bool truthy(const AbstractValue& value, bool& result) {
  if (value.kind == ValueKind::boolean) { result = value.boolean; return true; }
  if (value.kind == ValueKind::nil) { result = false; return true; }
  if (value.kind == ValueKind::number) { result = true; return true; }
  return false;
}
AbstractValue join_value(const AbstractValue& a, const AbstractValue& b) {
  return a == b ? a : AbstractValue{};
}

AbstractValue evaluate(const Node& node, const State& state) {
  switch (node.kind) {
    case NodeKind::number: {
      std::string text;
      for (char16_t c : node.text) { if (c > 0x7f) return {}; text.push_back(static_cast<char>(c)); }
      char* end = nullptr;
      const double value = std::strtod(text.c_str(), &end);
      return end && end != text.c_str() && *end == '\0' && std::isfinite(value) ? AbstractValue::numeric(value) : AbstractValue{};
    }
    case NodeKind::nil_literal: return AbstractValue::nil();
    case NodeKind::bool_literal: return AbstractValue::truth(node.text == u"true");
    case NodeKind::name:
      return node.binding_id < state.size() ? state[node.binding_id] : AbstractValue{};
    case NodeKind::paren:
    case NodeKind::type_cast:
      return node.children.empty() ? AbstractValue{} : evaluate(*node.children[0], state);
    case NodeKind::unary: {
      if (node.children.empty()) return {};
      const auto value = evaluate(*node.children[0], state);
      if (node.text == u"-") return value.kind == ValueKind::number ? AbstractValue::numeric(-value.number) : AbstractValue{};
      if (node.text == u"not") { bool b; return truthy(value, b) ? AbstractValue::truth(!b) : AbstractValue{}; }
      return {};
    }
    case NodeKind::binary: {
      if (node.children.size() < 2) return {};
      const auto left = evaluate(*node.children[0], state);
      if (node.text == u"and" || node.text == u"or") {
        bool b;
        if (!truthy(left, b)) return {};
        if ((node.text == u"and" && !b) || (node.text == u"or" && b)) return left;
        return evaluate(*node.children[1], state);
      }
      const auto right = evaluate(*node.children[1], state);
      if (left.kind == ValueKind::number && right.kind == ValueKind::number) {
        const double a = left.number, b = right.number;
        if (node.text == u"+") return AbstractValue::numeric(a + b);
        if (node.text == u"-") return AbstractValue::numeric(a - b);
        if (node.text == u"*") return AbstractValue::numeric(a * b);
        if (node.text == u"/" && b != 0) return AbstractValue::numeric(a / b);
        if (node.text == u"//" && b != 0) return AbstractValue::numeric(std::floor(a / b));
        if (node.text == u"%" && b != 0) return AbstractValue::numeric(a - std::floor(a / b) * b);
        if (node.text == u"==") return AbstractValue::truth(a == b);
        if (node.text == u"~=") return AbstractValue::truth(a != b);
        if (node.text == u"<") return AbstractValue::truth(a < b);
        if (node.text == u">") return AbstractValue::truth(a > b);
        if (node.text == u"<=") return AbstractValue::truth(a <= b);
        if (node.text == u">=") return AbstractValue::truth(a >= b);
      }
      if (node.text == u"==" || node.text == u"~=") {
        if (left.kind == ValueKind::nil && right.kind == ValueKind::nil) return AbstractValue::truth(node.text == u"==");
        if (left.kind == ValueKind::boolean && right.kind == ValueKind::boolean)
          return AbstractValue::truth((left.boolean == right.boolean) == (node.text == u"=="));
      }
      return {};
    }
    default: return {};
  }
}

void set_binding(State& state, const Node& name, AbstractValue value) {
  if (name.binding_id < state.size()) state[name.binding_id] = value;
}
void transfer(const BasicBlock& block, State& state) {
  const Node* node = block.statement;
  if (!node) return;
  switch (node->kind) {
    case NodeKind::local_decl: {
      std::vector<AbstractValue> values;
      for (std::size_t i = node->arity; i < node->children.size(); ++i) values.push_back(evaluate(*node->children[i], state));
      for (std::size_t i = 0; i < node->arity; ++i)
        set_binding(state, *node->children[i], values.size() == node->arity ? values[i] : AbstractValue{});
      break;
    }
    case NodeKind::local_function:
      if (!node->children.empty()) set_binding(state, *node->children[0], {});
      break;
    case NodeKind::assignment: {
      std::vector<AbstractValue> values;
      for (std::size_t i = node->arity; i < node->children.size(); ++i) values.push_back(evaluate(*node->children[i], state));
      for (std::size_t i = 0; i < node->arity; ++i) {
        const auto& target = *node->children[i];
        if (target.kind == NodeKind::name && node->text == u"=")
          set_binding(state, target, values.size() == node->arity ? values[i] : AbstractValue{});
        else if (target.kind == NodeKind::name) set_binding(state, target, {});
      }
      break;
    }
    case NodeKind::numeric_for:
    case NodeKind::generic_for:
      for (std::size_t i = 0; i < node->arity && i < node->children.size(); ++i) set_binding(state, *node->children[i], {});
      break;
    default: break;
  }
}
}  // namespace

DataflowResult constant_propagation(const ControlFlowGraph& cfg, const Resolution& resolution) {
  const auto blocks = cfg.blocks.size();
  const auto variables = resolution.bindings.size();
  DataflowResult result;
  result.in.assign(blocks, State(variables));
  result.out.assign(blocks, State(variables));
  result.reachable.assign(blocks, false);
  std::vector<bool> initialized(blocks, false);
  initialized[cfg.entry] = true;

  bool changed = true;
  const std::size_t limit = std::max<std::size_t>(32, blocks * 4 + 1);
  while (changed && result.iterations < limit) {
    changed = false;
    ++result.iterations;
    for (const auto& block : cfg.blocks) {
      State incoming(variables);
      bool has_in = block.id == cfg.entry;
      if (block.id != cfg.entry) {
        for (const auto& pred : cfg.blocks) {
          if (!initialized[pred.id]) continue;
          for (const auto successor : pred.successors) {
            if (successor != block.id) continue;
            if (!has_in) { incoming = result.out[pred.id]; has_in = true; }
            else for (std::size_t v = 0; v < variables; ++v) incoming[v] = join_value(incoming[v], result.out[pred.id][v]);
          }
        }
      }
      if (!has_in) continue;
      result.reachable[block.id] = true;
      State outgoing = incoming;
      transfer(block, outgoing);
      if (!initialized[block.id] || result.in[block.id] != incoming || result.out[block.id] != outgoing) {
        initialized[block.id] = true;
        result.in[block.id] = std::move(incoming);
        result.out[block.id] = std::move(outgoing);
        changed = true;
      }
    }
  }
  return result;
}
}  // namespace prometheus
