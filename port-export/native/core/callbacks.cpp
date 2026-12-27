#include "callbacks.hpp"

#include "mentions.hpp"
#include "passes.hpp"
#include "predicates.hpp"
#include "scope.hpp"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

namespace prometheus {
namespace js {
namespace {

// src/flow.js ba.m: a local function with no self reference, or `local f = function ... end`.
struct Callback {
  Binding* binding;
  S name;
  JN* value;  // the Function node
};

std::optional<Callback> callback_of(JN& statement) {
  if (statement.kind == JK::LocalFunction) {
    if (!statement.binding || !statement.a || mentions_spelling(*statement.a, statement.str)) return std::nullopt;
    return Callback{statement.binding, statement.str, statement.a.get()};
  }
  const auto single = single_local(&statement);
  if (!single) return std::nullopt;
  JN* value = bare(single->value);
  if (!value || value->kind != JK::Function) return std::nullopt;
  return Callback{single->binding, single->name, value};
}

// src/flow.js ba.p: per binding of a block, how many Names mention it, the first one, its statement
// index and whether that first one sits directly in the block (not inside a nested block).
struct Use {
  std::size_t count = 0;
  JN* node = nullptr;
  std::size_t at = 0;
  bool direct = false;
};

void count_uses(JN& node, std::size_t statement, std::size_t depth, std::map<const Binding*, Use>& out) {
  if (node.kind == JK::Name && node.binding) {
    auto found = out.find(node.binding);
    if (found == out.end()) {
      out[node.binding] = Use{1, &node, statement, depth == 0};
    } else {
      found->second.count += 1;
    }
  }
  const std::size_t inner = depth + (node.kind == JK::Block ? 1 : 0);
  for_each_child(node, [&](NP& child) { count_uses(*child, statement, inner, out); });
}

// src/flow.js ba.n: every binding declared inside `root`.
void declared_inside(JN& node, std::set<const Binding*>& out) {
  for (Binding* binding : node.bindings) {
    if (binding) out.insert(binding);
  }
  if ((node.kind == JK::LocalFunction || node.kind == JK::NumericFor) && node.binding) out.insert(node.binding);
  for_each_child(node, [&](NP& child) { declared_inside(*child, out); });
}

// src/flow.js ba.o: every free name the function reads is safe to move to the use site.
bool movable(JN& value, const std::map<S, std::size_t>& counts) {
  std::set<const Binding*> inner;
  declared_inside(value, inner);
  for (const Binding* binding : names_read(value)) {
    if (inner.count(binding)) continue;
    if (binding->name.empty()) return false;
    if (is_local(binding)) {
      const auto found = counts.find(binding->name);
      if (found == counts.end() || found->second != 1) return false;
    } else if (counts.count(binding->name)) {
      return false;
    }
  }
  return true;
}

// src/flow.js az.ai/aj: the parent of `target` inside `root` (null when absent), and whether the
// reference is an operator operand, an index, or a callee.
JN* parent_in(JN& root, const JN* target) {
  JN* found = nullptr;
  std::function<void(JN&)> visit = [&](JN& node) {
    for_each_child(node, [&](NP& child) {
      if (child.get() == target) found = &node;
      if (!found) visit(*child);
    });
  };
  visit(root);
  return found;
}

bool used_as_operand(JN& statement, const JN* use) {
  JN* parent = parent_in(statement, use);
  if (!parent) return false;
  switch (parent->kind) {
    case JK::Unary: case JK::Binary: case JK::Index: return true;
    case JK::Call: case JK::MethodCall: return bare(parent->a.get()) == use || parent->a.get() == use;
    default: return false;
  }
}

}  // namespace

std::size_t inline_callbacks(JN& chunk) {
  const std::map<S, std::size_t> counts = declaration_counts(chunk);
  std::size_t inlined = 0;
  std::function<void(JN&)> visit = [&](JN& node) {
    if (node.kind == JK::Block) {
      // src/flow.js `q` also skips blocks holding a label. The native AST has no labels (Lua 5.1 and
      // Luau have no goto), so that bailout cannot fire on in-scope input and is omitted.
      std::optional<std::map<const Binding*, Use>> uses;  // src/flow.js `d`, once per block
      for (std::size_t b = 0; b < node.list.size(); ++b) {
        auto callback = callback_of(*node.list[b]);
        if (!callback || !is_local(callback->binding)) continue;
        if (!uses) {
          uses.emplace();
          for (std::size_t at = 0; at < node.list.size(); ++at) count_uses(*node.list[at], at, 0, *uses);
        }
        const auto found = uses->find(callback->binding);
        if (found == uses->end()) continue;
        const Use& use = found->second;
        if (use.count != 1 || !use.direct || use.at <= b) continue;
        JN* loop_candidate = node.list[use.at].get();
        if (loop_candidate->kind == JK::While || loop_candidate->kind == JK::Repeat) continue;
        if (used_as_operand(*loop_candidate, use.node)) continue;
        if (!movable(*callback->value, counts)) continue;

        // Move the function out of the declaration, put it at the use, leave `do end` behind.
        JN& declaration = *node.list[b];
        NP function = declaration.kind == JK::LocalFunction ? std::move(declaration.a)
                                                           : take_bare(declaration.list[0]);
        JN* use_node = use.node;
        auto replace = [&](NP& slot) {
          if (slot.get() == use_node) slot = std::move(function);
        };
        transform(node.list[use.at], replace);
        auto empty = std::make_unique<JN>(JK::Do);
        empty->a = std::make_unique<JN>(JK::Block);
        node.list[b] = std::move(empty);
        inlined += 1;
      }
    }
    for_each_child(node, [&](NP& child) { visit(*child); });
  };
  visit(chunk);
  return inlined;
}

}  // namespace js
}  // namespace prometheus
