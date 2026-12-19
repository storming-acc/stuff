#include "fill.hpp"

#include "mentions.hpp"
#include "positions.hpp"
#include "predicates.hpp"
#include "scope.hpp"
#include "visibility.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace prometheus {
namespace js {
namespace {


// src/flow.js au.ag (harmless): a local function, a declaration with quiet values, or an
// assignment to locals with quiet values.
bool harmless(const JN& statement) {
  if (statement.kind == JK::LocalFunction) return true;
  if (statement.kind == JK::LocalDeclaration) {
    return std::all_of(statement.list.begin(), statement.list.end(),
                       [](const NP& value) { return quiet(value.get()); });
  }
  if (statement.kind != JK::Assignment) return false;
  const bool locals = std::all_of(statement.list.begin(), statement.list.end(), [](const NP& target) {
    const JN* name = bare(target.get());
    return name && name->kind == JK::Name && is_local(name->binding);
  });
  return locals && std::all_of(statement.list2.begin(), statement.list2.end(),
                               [](const NP& value) { return quiet(value.get()); });
}

// src/flow.js au.ah: the subtree of `root` assigns one of `bindings`.
bool assigns_any(JN& root, const std::set<const Binding*>& bindings) {
  if (root.kind == JK::Assignment) {
    for (const auto& target : root.list) {
      const JN* name = bare(target.get());
      if (name && name->kind == JK::Name && bindings.count(name->binding)) return true;
    }
  }
  bool found = false;
  for_each_child(root, [&](NP& child) {
    if (!found) found = assigns_any(*child, bindings);
  });
  return found;
}

// Every Name in the subtree of `root`.
void names_in(JN& root, std::vector<const JN*>& out) {
  if (root.kind == JK::Name) out.push_back(&root);
  for_each_child(root, [&](NP& child) { names_in(*child, out); });
}

struct Candidate {
  JN* block;
  Binding* binding;
  JN* declaration;   // the bare `local x`
  JN* store;         // the `x = value` statement
  JN* value;         // its value (moved into the new declaration)
  JN* target;        // the Name node the store writes
};

// src/flow.js au.ai: the candidates of one block, in statement order.
std::vector<Candidate> candidates(JN& block, const Positions& positions) {
  std::vector<Candidate> out;
  std::optional<Mentions> mentions;
  for (std::size_t j = 0; j < block.list.size(); ++j) {
    JN& declaration = *block.list[j];
    if (declaration.kind != JK::LocalDeclaration || !declaration.list.empty()) continue;
    for (Binding* binding : declaration.bindings) {
      if (!is_local(binding)) continue;
      if (!mentions) mentions = mentions_of(block, true);
      const Mention* first = next_mention(*mentions, binding, j);
      if (!first) continue;
      const std::size_t p = first->at;
      JN& store = *block.list[p];
      if (store.kind != JK::Assignment || store.list.size() != 1 || store.list2.size() != 1) continue;
      const JN* name = bare(store.list[0].get());
      if (!name || name->kind != JK::Name || name->binding != binding || first->nodes.size() != 1) continue;
      JN* value = store.list2[0].get();
      if (!quiet(value)) continue;
      std::vector<const JN*> names;
      names_in(*value, names);
      bool visible = true;
      std::set<const Binding*> used;
      for (const JN* node : names) {
        if (!is_local(node->binding) || !sees_declaration(positions, node->binding, &declaration)) {
          visible = false;
          break;
        }
        used.insert(node->binding);
      }
      if (!visible) continue;
      bool clear = true;
      for (std::size_t a = j + 1; a < p && clear; ++a) {
        if (!harmless(*block.list[a]) || assigns_any(*block.list[a], used)) clear = false;
      }
      if (!clear) continue;
      out.push_back(Candidate{&block, binding, &declaration, &store, value,
                              const_cast<JN*>(name)});
    }
  }
  return out;
}

}  // namespace

std::size_t fill_declarations(JN& chunk) {
  const Positions positions(chunk);
  // Every block's candidates, collected before the tree changes (src/flow.js collects all first).
  std::vector<Candidate> all;
  std::vector<JN*> blocks;
  std::function<void(JN&)> visit = [&](JN& node) {
    if (node.kind == JK::Block) {
      for (Candidate& candidate : candidates(node, positions)) all.push_back(candidate);
    }
    for_each_child(node, [&](NP& child) { visit(*child); });
  };
  visit(chunk);
  if (all.empty()) return 0;

  // Group by block in first-seen order (src/flow.js `f`).
  std::vector<JN*> order;
  std::map<JN*, std::vector<Candidate*>> groups;
  for (Candidate& candidate : all) {
    if (!groups.count(candidate.block)) order.push_back(candidate.block);
    groups[candidate.block].push_back(&candidate);
  }

  std::size_t count = 0;
  std::vector<NP> retired;
  for (JN* block : order) {
    std::set<const JN*> stores;
    std::map<const JN*, std::vector<NP>> inserted;  // declaration -> new declarations before it
    for (Candidate* candidate : groups[block]) {
      stores.insert(candidate->store);
      auto declaration = std::make_unique<JN>(JK::LocalDeclaration);
      declaration->names.push_back(candidate->binding->name);
      declaration->bindings.push_back(candidate->binding);
      declaration->list.push_back(std::move(candidate->store->list2[0]));
      JN* replacement = declaration.get();

      JN& old = *candidate->declaration;
      const auto index = std::find(old.names.begin(), old.names.end(), candidate->binding->name);
      if (index != old.names.end()) {
        const auto position = static_cast<std::size_t>(index - old.names.begin());
        old.names.erase(index);
        if (position < old.bindings.size()) old.bindings.erase(old.bindings.begin() + position);
      }
      candidate->binding->declaration = replacement;
      candidate->binding->initializer = replacement;
      auto& writes = candidate->binding->writes;
      const auto write = std::find(writes.begin(), writes.end(), candidate->target);
      if (write != writes.end()) writes.erase(write);
      inserted[candidate->declaration].push_back(std::move(declaration));
      count += 1;
    }
    std::vector<NP> rebuilt;
    for (NP& statement : block->list) {
      const auto found = inserted.find(statement.get());
      if (found != inserted.end()) {
        for (NP& declaration : found->second) rebuilt.push_back(std::move(declaration));
      }
      if (stores.count(statement.get())) {
        retired.push_back(std::move(statement));
      } else {
        rebuilt.push_back(std::move(statement));
      }
    }
    block->list = std::move(rebuilt);
  }
  return count;
}

}  // namespace js
}  // namespace prometheus
