#include "vars.hpp"

#include "passes.hpp"
#include "scope.hpp"

#include <map>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace prometheus {
namespace js {
namespace {

// Module-level constant `i` of 08-vars: the first five names of the `i` category.
const char16_t* const kIndexNames[] = {u"i", u"j", u"k", u"m", u"n"};

// The reserved set of 08-vars (`k`): these keywords, `self` and `_ENV`, plus every global name.
// `continue` is not in this list; it is rejected by the identifier check instead.
const char16_t* const kReservedWords[] = {
    u"and", u"break", u"do", u"else", u"elseif", u"end", u"false", u"for", u"function", u"goto",
    u"if", u"in", u"local", u"nil", u"not", u"or", u"repeat", u"return", u"then", u"true",
    u"until", u"while", u"self", u"_ENV"};

// Visits every node in pre-order (enter, then children), the order of src/traversal.js walk().
template <class F>
void walk(JN& node, F& enter) {
  enter(node);
  for_each_child(node, [&](NP& child) { walk(*child, enter); });
}

}  // namespace

std::set<S> reserved_names(JN& block) {
  std::set<S> out;
  for (const char16_t* word : kReservedWords) out.insert(word);
  auto collect = [&](JN& node) {
    if (is_global_name(&node)) out.insert(node.str);
  };
  walk(block, collect);
  return out;
}

// Bindings that are only ever assigned functions (`n` in the reference): function declarations
// and assignments whose value is a function literal, with no other writes.
std::set<const Binding*> function_only(JN& block) {
  struct Use { std::size_t functions = 0; std::size_t other = 0; };
  std::map<const Binding*, Use> uses;
  auto record = [&](const JN* target, const JN* value) {
    if (!target || target->kind != JK::Name || !target->binding) return;
    Use& use = uses[target->binding];
    if (value && value->kind == JK::Function) use.functions += 1;
    else use.other += 1;
  };
  auto visit = [&](JN& node) {
    if (node.kind == JK::FunctionDeclaration) {
      record(node.a.get(), node.b.get());
    } else if (node.kind == JK::Assignment) {
      const bool same = node.list2.size() == node.list.size();
      for (std::size_t c = 0; c < node.list.size(); ++c) {
        record(node.list[c].get(), same ? node.list2[c].get() : nullptr);
      }
    }
  };
  walk(block, visit);
  std::set<const Binding*> out;
  for (const auto& entry : uses) {
    if (entry.second.functions && !entry.second.other) out.insert(entry.first);
  }
  return out;
}

// Categories of 08-vars `o`: p (parameter), f (function), v (value), i (numeric loop variable).
// The first category recorded for a binding wins; the list keeps first-seen order.
std::vector<std::pair<Binding*, char>> categories(JN& block) {
  const auto functions = function_only(block);
  std::vector<std::pair<Binding*, char>> order;
  std::set<Binding*> seen;
  auto add = [&](Binding* binding, char category) {
    if (!binding || seen.count(binding)) return;
    seen.insert(binding);
    order.emplace_back(binding, category);
  };
  auto visit = [&](JN& node) {
    switch (node.kind) {
      case JK::Function:
        for (std::size_t c = 0; c < node.bindings.size(); ++c) {
          // A method's `self` (and a parameter literally named self) is never renamed.
          const bool self = c < node.names.size() && node.names[c] == u"self";
          if (!self) add(node.bindings[c], 'p');
        }
        break;
      case JK::LocalFunction:
        add(node.binding, 'f');
        break;
      case JK::NumericFor:
        add(node.binding, 'i');
        break;
      case JK::GenericFor:
        for (Binding* binding : node.bindings) add(binding, 'v');
        break;
      case JK::LocalDeclaration: {
        const bool same = node.list.size() == node.names.size();
        for (std::size_t g = 0; g < node.bindings.size(); ++g) {
          const JN* value = same ? node.list[g].get() : nullptr;
          const bool function = (value && value->kind == JK::Function) || functions.count(node.bindings[g]);
          add(node.bindings[g], function ? 'f' : 'v');
        }
        break;
      }
      default:
        break;
    }
  };
  walk(block, visit);
  return order;
}

// Name allocator (`m` in the reference): one counter per category, skipping taken names.
Namer::Namer(std::set<S>& used) : used_(&used) {}

S Namer::next(char category) {
  for (int attempt = 0; attempt < 100000; ++attempt) {
    counters_[category] += 1;
    const std::size_t n = counters_[category];
    S name;
    if (category == 'i' && n <= 5) {
      name = kIndexNames[n - 1];
    } else {
      name = S(1, static_cast<char16_t>(category));
      for (char ch : std::to_string(n)) name.push_back(static_cast<char16_t>(ch));
    }
    if (!used_->count(name) && plain_identifier_public(name)) {
      used_->insert(name);
      return name;
    }
  }
  throw std::runtime_error("rename: name pool exhausted");
}

// Applies the plan (`q` in the reference). Returns the number of Name nodes whose name changed.
std::size_t apply_plan(JN& block, const std::map<const Binding*, S>& plan) {
  std::size_t mentions = 0;
  auto rename_list = [&](std::vector<S>& names, const std::vector<Binding*>& bindings) {
    for (std::size_t d = 0; d < names.size() && d < bindings.size(); ++d) {
      const auto found = plan.find(bindings[d]);
      if (found != plan.end()) names[d] = found->second;
    }
  };
  auto visit = [&](JN& node) {
    switch (node.kind) {
      case JK::Function:
        rename_list(node.names, node.bindings);
        break;
      case JK::LocalDeclaration:
        rename_list(node.names, node.bindings);
        break;
      case JK::GenericFor:
        rename_list(node.names, node.bindings);
        break;
      case JK::LocalFunction: {
        const auto found = plan.find(node.binding);
        if (found != plan.end()) node.str = found->second;
        break;
      }
      case JK::NumericFor: {
        const auto found = plan.find(node.binding);
        if (found != plan.end()) node.str = found->second;
        break;
      }
      case JK::Name: {
        if (!node.binding) break;
        const auto found = plan.find(node.binding);
        if (found != plan.end() && node.str != found->second) {
          node.str = found->second;
          mentions += 1;
        }
        break;
      }
      default:
        break;
    }
  };
  walk(block, visit);
  return mentions;
}

RenameCounts rename_locals(JN& block) {
  RenameCounts counts;
  Resolution resolution = resolve(block);  // a.resolve() in the reference
  auto used = reserved_names(block);
  const auto order = categories(block);
  if (!order.empty()) {
    Namer namer(used);
    std::map<const Binding*, S> plan;
    for (const auto& entry : order) plan[entry.first] = namer.next(entry.second);
    counts.bindings = plan.size();
    counts.mentions = apply_plan(block, plan);
  }
  detach_bindings(block);
  return counts;
}

}  // namespace js
}  // namespace prometheus
