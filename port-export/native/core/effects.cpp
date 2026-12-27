#include "effects.hpp"

#include <vector>

namespace prometheus {
namespace js {
namespace {

// The children of a node in the reference order (src/traversal.js CHILDREN, forward order).
std::vector<JN*> children_of(JN& node) {
  std::vector<JN*> out;
  for_each_child(node, [&](NP& child) {
    if (child) out.push_back(child.get());
  });
  return out;
}

Binding* bare_binding(JN* node) { return node ? node->binding : nullptr; }

JN* unparen_expression(JN* node) {
  while (node && node->kind == JK::Paren) node = node->a.get();
  return node;
}

// src/flow.js w `g`: the Function node a value stands for (parentheses removed), or null.
JN* function_value(JN* node) {
  JN* value = unparen_expression(node);
  return value && value->kind == JK::Function ? value : nullptr;
}

}  // namespace

BindingSet collect_writes(JN& root, bool include_nested, const std::map<const Binding*, const Binding*>* copies,
                          BindingSet* locals) {
  BindingSet written;
  auto declare = [&](const Binding* binding) {
    if (!binding) return;
    written.insert(binding);
    if (locals) locals->insert(binding);
  };
  // src/flow.js z.K `g`: the target of an assignment. An index or a parenthesised base writes the
  // root name of the chain, and that name's copy (when it has one) too.
  auto target = [&](JN* expression) {
    JN* value = unparen_expression(expression);
    if (!value) return;
    if (value->kind == JK::Name) {
      if (value->binding) written.insert(value->binding);
      return;
    }
    JN* root_name = value;
    while (root_name && (root_name->kind == JK::Index || root_name->kind == JK::Paren)) root_name = root_name->a.get();
    if (!root_name || root_name->kind != JK::Name || !root_name->binding) return;
    written.insert(root_name->binding);
    if (copies) {
      const auto found = copies->find(root_name->binding);
      if (found != copies->end() && found->second) written.insert(found->second);
    }
  };
  std::vector<JN*> stack = {&root};
  while (!stack.empty()) {
    JN* node = stack.back();
    stack.pop_back();
    if (node->kind == JK::Function && node != &root && !include_nested) continue;
    if (node->kind == JK::Assignment) {
      for (const auto& expression : node->list) target(expression.get());
    } else if (node->kind == JK::LocalDeclaration || node->kind == JK::GenericFor || node->kind == JK::Function) {
      for (Binding* binding : node->bindings) declare(binding);
    } else if (node->kind == JK::LocalFunction || node->kind == JK::NumericFor) {
      declare(node->binding);
    }
    const auto children = children_of(*node);
    for (auto it = children.rbegin(); it != children.rend(); ++it) stack.push_back(*it);
  }
  return written;
}

BindingSet collect_reads(JN& root, bool include_nested) {
  // The reference uses one explicit stack holding nodes, binding-write markers and the bindings they
  // mark. A binding is read only while it is not yet written in evaluation order.
  struct Token {
    JN* node;
    const Binding* binding;
    bool write;
  };
  BindingSet reads;
  BindingSet written;
  std::vector<Token> stack = {{&root, nullptr, false}};
  auto push_list = [&](const std::vector<NP>& list) {
    for (std::size_t i = list.size(); i-- > 0;) stack.push_back({list[i].get(), nullptr, false});
  };
  while (!stack.empty()) {
    const Token token = stack.back();
    stack.pop_back();
    if (token.write) {
      if (token.binding) written.insert(token.binding);
      continue;
    }
    JN* node = token.node;
    if (!node) continue;
    switch (node->kind) {
      case JK::Name:
        if (node->binding && !written.count(node->binding)) reads.insert(node->binding);
        break;
      case JK::Assignment:
        for (std::size_t i = node->list.size(); i-- > 0;) {
          JN* value = unparen_expression(node->list[i].get());
          if (value && value->kind == JK::Name) {
            stack.push_back({nullptr, value->binding, true});
          } else {
            stack.push_back({value, nullptr, false});
          }
        }
        push_list(node->list2);
        break;
      case JK::GenericFor:
      case JK::LocalDeclaration:
        if (node->kind == JK::GenericFor) stack.push_back({node->a.get(), nullptr, false});
        for (Binding* binding : node->bindings) stack.push_back({nullptr, binding, true});
        push_list(node->list);
        break;
      case JK::NumericFor:
        stack.push_back({node->d.get(), nullptr, false});
        stack.push_back({nullptr, node->binding, true});
        stack.push_back({node->c.get(), nullptr, false});
        stack.push_back({node->b.get(), nullptr, false});
        stack.push_back({node->a.get(), nullptr, false});
        break;
      case JK::Function:
        if (node != &root && !include_nested) break;
        for (const Binding* binding : node->bindings) {
          if (binding) written.insert(binding);
        }
        stack.push_back({node->a.get(), nullptr, false});
        break;
      case JK::LocalFunction:
        if (node->binding) written.insert(node->binding);
        stack.push_back({node->a.get(), nullptr, false});
        break;
      default: {
        const auto children = children_of(*node);
        for (auto it = children.rbegin(); it != children.rend(); ++it) stack.push_back({*it, nullptr, false});
        break;
      }
    }
  }
  return reads;
}

BindingSet declared_bindings(JN& root) {
  BindingSet out;
  std::vector<JN*> stack = {&root};
  while (!stack.empty()) {
    JN* node = stack.back();
    stack.pop_back();
    for (const Binding* binding : node->bindings) {
      if (binding) out.insert(binding);
    }
    if ((node->kind == JK::LocalFunction || node->kind == JK::NumericFor) && node->binding) out.insert(node->binding);
    for (JN* child : children_of(*node)) stack.push_back(child);
  }
  return out;
}

Writes::Writes(JN& chunk, const std::map<const Binding*, const Binding*>* copies)
    : chunk_(&chunk), copies_(copies) {
  collect(chunk);
}

void Writes::collect(JN& root) {
  std::vector<JN*> stack = {&root};
  auto add = [&](const Binding* binding, JN* function) {
    if (!binding || !function) return;
    carriers_[binding].insert(function);
  };
  while (!stack.empty()) {
    JN* node = stack.back();
    stack.pop_back();
    if (node->kind == JK::LocalFunction) {
      add(node->binding, node->a.get());
    } else if (node->kind == JK::FunctionDeclaration) {
      if (node->a && node->a->kind == JK::Name) add(node->a->binding, node->b.get());
    } else if (node->kind == JK::LocalDeclaration || node->kind == JK::Assignment) {
      const bool declaring = node->kind == JK::LocalDeclaration;
      const auto& values = declaring ? node->list : node->list2;
      for (std::size_t f = 0; f < values.size(); ++f) {
        JN* function = function_value(values[f].get());
        if (!function) continue;
        if (declaring) {
          if (f < node->bindings.size()) add(node->bindings[f], function);
          continue;
        }
        if (f < node->list.size() && node->list[f] && node->list[f]->kind == JK::Name) {
          add(node->list[f]->binding, function);
        }
      }
    }
    if (node->kind == JK::Function) summarise(node);
    for (JN* child : children_of(*node)) stack.push_back(child);
  }
}

Writes::Facts Writes::summarise(JN* fn) {
  BindingSet locals;
  for (const Binding* binding : fn->bindings) {
    if (binding) locals.insert(binding);
  }
  Facts facts;
  facts.writes = collect_writes(*fn->a, true, copies_, &locals);
  facts.reads = collect_reads(*fn->a, true);
  for (const Binding* local : locals) {
    facts.writes.erase(local);
    facts.reads.erase(local);
  }
  direct_[fn] = facts;
  return facts;
}

const Writes::Effects& Writes::effects(const JN* fn) {
  const auto cached = resolved_.find(fn);
  if (cached != resolved_.end()) return cached->second;
  Effects result;
  std::vector<const JN*> pending = {fn};
  std::set<const JN*> queued = {fn};
  for (std::size_t i = 0; i < pending.size(); ++i) {
    const auto facts = direct_.find(pending[i]);
    if (facts == direct_.end()) continue;
    for (const Binding* write : facts->second.writes) result.writes.insert(write);
    for (const Binding* read : facts->second.reads) {
      if (result.reads.count(read)) continue;
      result.reads.insert(read);
      const auto targets = carriers_.find(read);
      if (targets == carriers_.end()) continue;
      for (const JN* target : targets->second) {
        if (queued.insert(target).second) pending.push_back(target);
      }
    }
  }
  return resolved_.emplace(fn, std::move(result)).first->second;
}

const BindingSet& Writes::free_reads(const JN* fn) {
  // effects() caches the result in resolved_, so the mutable entry can be updated in place.
  effects(fn);
  Effects& result = resolved_.at(fn);
  if (!result.free) {
    BindingSet free;
    for (const Binding* read : result.reads) {
      if (!result.writes.count(read)) free.insert(read);
    }
    result.free = std::move(free);
  }
  return *result.free;
}

const BindingSet& Writes::writes_of(const JN* fn) { return effects(fn).writes; }

BindingSet Writes::writes_of_node(JN& node, const BindingSet& reads) {
  BindingSet writes = collect_writes(node, false, copies_, nullptr);
  for (const Binding* read : reads) {
    const auto functions = carriers_.find(read);
    if (functions == carriers_.end()) continue;
    for (const JN* fn : functions->second) {
      for (const Binding* write : writes_of(fn)) writes.insert(write);
    }
  }
  return writes;
}

const std::set<const JN*>& Writes::carriers_of(const Binding* binding) const {
  const auto found = carriers_.find(binding);
  return found == carriers_.end() ? empty_functions_ : found->second;
}

}  // namespace js
}  // namespace prometheus
