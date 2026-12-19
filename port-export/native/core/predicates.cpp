#include "predicates.hpp"

#include "scope.hpp"

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

namespace prometheus {
namespace js {
namespace {

// Visits a subtree like src/traversal.js walk() with an enter and a leave callback: a node whose
// enter returns false is skipped entirely (no children, no leave).
template <class Enter, class Leave>
void walk_with_leave(const JN& node, Enter& enter, Leave& leave) {
  JN& mutable_node = const_cast<JN&>(node);
  if (!enter(node)) return;
  for_each_child(mutable_node, [&](NP& child) { walk_with_leave(*child, enter, leave); });
  leave(node);
}

bool subtree_contains(const JN& root, const JN* target) {
  if (&root == target) return true;
  bool found = false;
  for_each_child(const_cast<JN&>(root), [&](NP& child) {
    if (!found && subtree_contains(*child, target)) found = true;
  });
  return found;
}

// src/flow.js as.j(): the index expressions that are assignment targets anywhere in `root`.
std::set<const JN*> index_targets(const JN& root) {
  std::set<const JN*> out;
  auto enter = [&](const JN& node) {
    if (node.kind == JK::Assignment) {
      for (const auto& target : node.list) {
        const JN* bound = bare(target.get());
        if (bound && bound->kind == JK::Index) out.insert(bound);
      }
    }
    return true;
  };
  auto leave = [](const JN&) {};
  walk_with_leave(root, enter, leave);
  return out;
}

}  // namespace

bool is_local(const Binding* binding) { return binding && binding->kind != Binding::Kind::Global; }

JN* bare(JN* node) {
  while (node && node->kind == JK::Paren) node = node->a.get();
  return node;
}

const JN* bare(const JN* node) {
  while (node && node->kind == JK::Paren) node = node->a.get();
  return node;
}

bool quiet(const JN* node) {
  if (!node) return true;
  switch (node->kind) {
    case JK::Nil: case JK::True: case JK::False: case JK::Number: case JK::String:
    case JK::Vararg: case JK::Name: case JK::Function:
      return true;
    case JK::Paren:
      return quiet(node->a.get());
    case JK::Table:
      for (const auto& entry : node->list) {
        if (entry->ekey && !quiet(entry->a.get())) return false;
        if (!quiet(entry->b.get())) return false;
      }
      return true;
    default:
      return false;
  }
}

bool quiet_before(const JN& root, const JN* target) {
  const auto targets = index_targets(root);
  std::vector<const JN*> candidates;  // src/flow.js `f`
  std::vector<const JN*> ancestors;   // src/flow.js `g`
  bool found = false;
  auto enter = [&](const JN& node) {
    if (found) return false;
    if (&node == target) {
      found = true;
      for (const JN* ancestor : ancestors) {
        const auto position = std::find(candidates.begin(), candidates.end(), ancestor);
        if (position != candidates.end()) candidates.erase(position);
      }
      return false;
    }
    if (!targets.count(&node)) candidates.push_back(&node);
    if (node.kind == JK::Function && !subtree_contains(node, target)) return false;
    ancestors.push_back(&node);
    return true;
  };
  auto leave = [&](const JN& node) {
    if (!found && !ancestors.empty() && ancestors.back() == &node) ancestors.pop_back();
  };
  walk_with_leave(root, enter, leave);
  if (!found) return false;
  return std::all_of(candidates.begin(), candidates.end(), [](const JN* node) { return quiet(node); });
}

std::set<const Binding*> names_read(JN& root) {
  std::set<const JN*> written;
  std::set<const Binding*> out;
  auto enter = [&](const JN& node) {
    if (node.kind == JK::Assignment) {
      for (const auto& target : node.list) {
        const JN* bound = bare(target.get());
        if (bound && bound->kind == JK::Name) written.insert(bound);
      }
    }
    if (node.kind == JK::Name && node.binding && !written.count(&node)) out.insert(node.binding);
    return true;
  };
  auto leave = [](const JN&) {};
  walk_with_leave(root, enter, leave);
  return out;
}

std::map<S, std::size_t> declaration_counts(JN& root) {
  std::set<const Binding*> seen;
  std::map<S, std::size_t> counts;
  auto declare = [&](const Binding* binding, const S& name) {
    if (!binding || seen.count(binding)) return;
    seen.insert(binding);
    counts[name] += 1;
  };
  auto enter = [&](const JN& node) {
    switch (node.kind) {
      case JK::Function:
        for (std::size_t c = 0; c < node.bindings.size() && c < node.names.size(); ++c) {
          declare(node.bindings[c], node.names[c]);
        }
        break;
      case JK::LocalDeclaration: case JK::GenericFor:
        for (std::size_t c = 0; c < node.bindings.size() && c < node.names.size(); ++c) {
          declare(node.bindings[c], node.names[c]);
        }
        break;
      case JK::LocalFunction: case JK::NumericFor:
        declare(node.binding, node.str);
        break;
      default: break;
    }
    return true;
  };
  auto leave = [](const JN&) {};
  walk_with_leave(root, enter, leave);
  return counts;
}

bool unshadowed(const std::map<S, std::size_t>& counts, const S& name) {
  const auto found = counts.find(name);
  return found != counts.end() && found->second == 1;
}

std::optional<SingleAssignment> single_assignment(JN* statement) {
  if (!statement || statement->kind != JK::Assignment) return std::nullopt;
  if (statement->list.size() != 1 || statement->list2.size() != 1) return std::nullopt;
  JN* target = bare(statement->list[0].get());
  if (!target || target->kind != JK::Name || !target->binding) return std::nullopt;
  return SingleAssignment{target, statement->list2[0].get()};
}

std::optional<SingleLocal> single_local(JN* statement) {
  if (!statement || statement->kind != JK::LocalDeclaration) return std::nullopt;
  if (statement->names.size() != 1 || statement->list.size() != 1) return std::nullopt;
  if (statement->bindings.empty() || !statement->bindings[0]) return std::nullopt;
  return SingleLocal{statement->bindings[0], statement->names[0], statement->list[0].get()};
}

std::set<S> chunk_names(JN& root) {
  std::set<S> out;
  auto enter = [&](const JN& node) {
    switch (node.kind) {
      case JK::Name: case JK::LocalFunction: case JK::NumericFor: out.insert(node.str); break;
      case JK::LocalDeclaration: case JK::GenericFor: case JK::Function:
        for (const S& name : node.names) out.insert(name);
        break;
      default: break;
    }
    return true;
  };
  auto leave = [](const JN&) {};
  walk_with_leave(root, enter, leave);
  return out;
}

bool empty_do(const JN* statement) {
  if (!statement || statement->kind != JK::Do) return false;
  return !statement->a || statement->a->list.empty();
}

NP take_bare(NP& slot) {
  NP* current = &slot;
  while ((*current)->kind == JK::Paren) current = &(*current)->a;
  return std::move(*current);
}

bool mentions_spelling(JN& root, const S& name) {
  if (root.kind == JK::Name && root.str == name) return true;
  bool found = false;
  for_each_child(root, [&](NP& child) {
    if (!found) found = mentions_spelling(*child, name);
  });
  return found;
}

std::map<const JN*, JN*> parent_map(JN& root) {
  std::map<const JN*, JN*> out;
  std::function<void(JN&)> visit = [&](JN& node) {
    for_each_child(node, [&](NP& child) {
      out[child.get()] = &node;
      visit(*child);
    });
  };
  visit(root);
  return out;
}

S fresh_name(std::set<S>& taken, const S& base) {
  for (std::size_t k = 1;; ++k) {
    const std::string digits = std::to_string(k);
    S name = base;
    for (char digit : digits) name.push_back(static_cast<char16_t>(digit));
    if (!taken.count(name)) {
      taken.insert(name);
      return name;
    }
  }
}

}  // namespace js
}  // namespace prometheus