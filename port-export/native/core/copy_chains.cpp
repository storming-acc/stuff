#include "copy_chains.hpp"

#include <functional>
#include <set>

namespace prometheus {
namespace copychains {
namespace {

// JS `i` (module `y`): strips parentheses.
const js::JN* unparen(const js::JN* node) {
  while (node && node->kind == js::JK::Paren) node = node->a.get();
  return node;
}

}  // namespace

SingleAssignments single_assignments(js::JN& chunk) {
  SingleAssignments out;
  std::set<const js::Binding*> dead;  // JS `e`: bindings that were written more than once
  // JS `f(a, c, d, f)`: binding `a` is written by the expression `expr` (f = assignment).
  auto consider = [&](const js::Binding* binding, const js::JN* expr, bool assignment) {
    if (!binding || binding->kind == js::Binding::Kind::Global || dead.count(binding)) return;
    if (out.value.count(binding) || binding->writes.size() != (assignment ? 1u : 0u)) {
      dead.insert(binding);
      out.value.erase(binding);
      return;
    }
    out.order.push_back(binding);
    out.value[binding] = expr;
  };
  // Pre-order walk: each node is seen before its children (JS `walk`), table entries transparent.
  std::function<void(js::JN&)> visit = [&](js::JN& node) {
    if (node.kind == js::JK::LocalDeclaration) {
      if (node.bindings.size() == node.list.size()) {
        for (size_t i = 0; i < node.bindings.size(); ++i) {
          consider(node.bindings[i], node.list[i].get(), false);
        }
      }
    } else if (node.kind == js::JK::LocalFunction) {
      if (node.binding) consider(node.binding, node.a.get(), false);
    } else if (node.kind == js::JK::Assignment) {
      if (node.list.size() == node.list2.size()) {
        for (size_t i = 0; i < node.list.size(); ++i) {
          const js::JN* target = unparen(node.list[i].get());
          if (target && target->kind == js::JK::Name) consider(target->binding, node.list2[i].get(), true);
        }
      }
    }
    js::for_each_child(node, [&](js::NP& child) {
      if (child) visit(*child);
    });
  };
  visit(chunk);
  return out;
}

const js::JN* lookup(const SingleAssignments& map, const js::Binding* binding) {
  if (!binding) return nullptr;
  auto found = map.value.find(binding);
  return found == map.value.end() ? nullptr : found->second;
}

std::vector<std::pair<const js::Binding*, const js::Binding*>> copy_targets(const SingleAssignments& map) {
  std::vector<std::pair<const js::Binding*, const js::Binding*>> out;
  for (const js::Binding* start : map.order) {
    if (!map.value.count(start)) continue;  // deleted from the map after it was inserted
    const js::Binding* end = start;
    std::set<const js::Binding*> seen{start};
    for (;;) {
      const js::JN* value = unparen(lookup(map, end));
      if (!value || value->kind != js::JK::Name || !value->binding || seen.count(value->binding)) break;
      seen.insert(value->binding);
      end = value->binding;
    }
    if (end != start) out.emplace_back(start, end);
  }
  return out;
}

}  // namespace copychains
}  // namespace prometheus
