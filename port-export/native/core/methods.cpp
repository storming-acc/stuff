#include "methods.hpp"

#include "passes.hpp"
#include "predicates.hpp"
#include "scope.hpp"

#include <functional>
#include <memory>
#include <set>
#include <vector>

namespace prometheus {
namespace js {
namespace {

// Every Name under `root` that refers to `binding` (src/flow.js `q`).
void names_of(JN& root, const Binding* binding, std::vector<JN*>& out) {
  if (root.kind == JK::Name && root.binding == binding) out.push_back(&root);
  for_each_child(root, [&](NP& child) { names_of(*child, binding, out); });
}

// src/flow.js au.aq: the key of `t.key` (an Index with a plain identifier string key), or null.
const S* index_key(const JN* index) {
  if (!index || index->kind != JK::Index) return nullptr;
  const JN* key = bare(index->b.get());
  if (!key || key->kind != JK::String || !plain_identifier_public(key->str)) return nullptr;
  return &key->str;
}

// src/flow.js au.ar: a chain of string-keyed indexes that starts at a name.
bool index_chain(const JN* target) {
  const JN* current = target;
  while (current && current->kind == JK::Index) {
    if (!index_key(current)) return false;
    current = bare(current->a.get());
  }
  return current && current->kind == JK::Name;
}

// Every MethodCall method name in the chunk (src/flow.js `ap`).
void called_methods(JN& root, std::set<S>& out) {
  if (root.kind == JK::MethodCall) out.insert(root.str);
  for_each_child(root, [&](NP& child) { called_methods(*child, out); });
}

}  // namespace

std::size_t assign_function_statements(JN& chunk) {
  std::size_t count = 0;
  std::function<void(JN&)> visit = [&](JN& node) {
    if (node.kind == JK::Block) {
      for (NP& statement : node.list) {
        if (statement->kind != JK::Assignment || statement->list.size() != 1 || statement->list2.size() != 1) continue;
        const JN* target = bare(statement->list[0].get());
        const JN* value = bare(statement->list2[0].get());
        if (!target || target->kind != JK::Name || !value || value->kind != JK::Function) continue;
        if (!plain_identifier_public(target->str)) continue;
        auto declaration = std::make_unique<JN>(JK::FunctionDeclaration);
        declaration->a = take_bare(statement->list[0]);
        declaration->b = take_bare(statement->list2[0]);
        statement = std::move(declaration);
        count += 1;
      }
    }
    for_each_child(node, [&](NP& child) { visit(*child); });
  };
  visit(chunk);
  return count;
}

std::size_t method_functions(JN& chunk) {
  std::set<S> methods;
  called_methods(chunk, methods);
  std::size_t count = 0;
  std::function<void(JN&)> visit = [&](JN& node) {
    if (node.kind == JK::Block) {
      for (NP& statement : node.list) {
        if (statement->kind != JK::Assignment || statement->list.size() != 1 || statement->list2.size() != 1) continue;
        JN* target = bare(statement->list[0].get());
        JN* value = bare(statement->list2[0].get());
        if (!value || value->kind != JK::Function || !value->a) continue;
        const S* key = index_key(target);
        if (!key || !index_chain(target)) continue;
        // The colon form needs a parameter, a method call of this key somewhere, and no `self` in
        // the body (src/flow.js `n`).
        const bool colon = methods.count(*key) && !value->names.empty() && !mentions_spelling(*value->a, u"self");
        if (colon) {
          Binding* first = value->bindings.empty() ? nullptr : value->bindings[0];
          if (first) {
            std::vector<JN*> uses;
            names_of(*value->a, first, uses);
            for (JN* use : uses) use->str = u"self";
            first->name = u"self";
          }
          value->names[0] = u"self";
        }
        auto declaration = std::make_unique<JN>(JK::FunctionDeclaration);
        declaration->a = take_bare(statement->list[0]);
        declaration->b = take_bare(statement->list2[0]);
        declaration->ee = colon;
        statement = std::move(declaration);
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
