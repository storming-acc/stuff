#include "functions.hpp"

#include "mentions.hpp"
#include "passes.hpp"
#include "predicates.hpp"
#include "scope.hpp"

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace prometheus {
namespace js {
namespace {

// Every Name that refers to `binding` under `root` (src/flow.js `q`).
std::size_t uses_of(JN& root, const Binding* binding) {
  std::size_t count = 0;
  if (root.kind == JK::Name && root.binding == binding) count += 1;
  for_each_child(root, [&](NP& child) { count += uses_of(*child, binding); });
  return count;
}

// Removes the name from a declaration's names and bindings (src/flow.js splice by name).
void drop_name(JN& declaration, const Binding* binding) {
  const auto index = std::find(declaration.names.begin(), declaration.names.end(), binding->name);
  if (index == declaration.names.end()) return;
  const auto position = static_cast<std::size_t>(index - declaration.names.begin());
  declaration.names.erase(index);
  if (position < declaration.bindings.size()) declaration.bindings.erase(declaration.bindings.begin() + position);
}

}  // namespace

std::size_t recursive_functions(JN& chunk) {
  std::size_t count = 0;
  std::function<void(JN&)> visit = [&](JN& node) {
    if (node.kind == JK::Block && !node.list.empty()) {
      // Mentions are indexed once per block (src/flow.js `e`), before the statements change.
      std::optional<Mentions> mentions;
      for (std::size_t g = 0; g < node.list.size(); ++g) {
        JN& declaration = *node.list[g];
        if (declaration.kind != JK::LocalDeclaration || !declaration.list.empty()) continue;
        const std::vector<Binding*> bindings = declaration.bindings;
        for (Binding* binding : bindings) {
          if (!is_local(binding) || !plain_identifier_public(binding->name)) continue;
          if (!mentions) mentions = mentions_of(node, false);
          const Mention* next = next_mention(*mentions, binding, g);
          if (!next || next->at >= node.list.size()) continue;
          const std::size_t at = next->at;
          JN& assignment = *node.list[at];
          if (assignment.kind != JK::Assignment || assignment.list.size() != 1 || assignment.list2.size() != 1) continue;
          const JN* target = bare(assignment.list[0].get());
          if (!target || target != next->nodes[0]) continue;
          JN* value = bare(assignment.list2[0].get());
          if (!value || value->kind != JK::Function || !value->a) continue;
          // Every other use of the binding must be inside the function body.
          if (uses_of(*value->a, binding) != next->nodes.size() - 1) continue;
          bool clear = true;
          for (std::size_t a = g + 1; a < at && clear; ++a) clear = !mentions_spelling(*node.list[a], binding->name);
          if (!clear) continue;

          // The function body moves into a local function statement at the assignment.
          NP function = take_bare(assignment.list2[0]);
          auto local = std::make_unique<JN>(JK::LocalFunction);
          local->str = binding->name;
          local->a = std::move(function);
          JN* replacement = local.get();
          node.list[at] = std::move(local);
          drop_name(declaration, binding);
          binding->declaration = replacement;
          binding->initializer = replacement;
          auto& writes = binding->writes;
          const auto write = std::find(writes.begin(), writes.end(), next->nodes[0]);
          if (write != writes.end()) writes.erase(write);
          count += 1;
        }
      }
    }
    for_each_child(node, [&](NP& child) { visit(*child); });
  };
  visit(chunk);
  return count;
}

std::size_t named_function_statements(JN& chunk) {
  std::size_t count = 0;
  std::function<void(JN&)> visit = [&](JN& node) {
    if (node.kind == JK::Block) {
      for (std::size_t e = 0; e < node.list.size(); ++e) {
        const auto single = single_local(node.list[e].get());
        if (!single) continue;
        JN* value = bare(single->value);
        if (!value || value->kind != JK::Function || !value->a || !plain_identifier_public(single->name)) continue;
        if (mentions_spelling(*value->a, single->name)) continue;
        Binding* binding = single->binding;
        // The function node moves out of the (possibly parenthesised) single value slot.
        NP function = take_bare(node.list[e]->list[0]);
        auto local = std::make_unique<JN>(JK::LocalFunction);
        local->str = single->name;
        local->a = std::move(function);
        JN* replacement = local.get();
        binding->declaration = replacement;
        binding->initializer = replacement;
        node.list[e] = std::move(local);
        count += 1;
      }
    }
    for_each_child(node, [&](NP& child) { visit(*child); });
  };
  visit(chunk);
  return count;
}

}  // namespace js
}  // namespace prometheus
