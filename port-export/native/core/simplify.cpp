#include "simplify.hpp"

#include "passes.hpp"
#include "predicates.hpp"
#include "scope.hpp"

#include <functional>
#include <set>
#include <vector>

namespace prometheus {
namespace js {
namespace {

using Graveyard = std::vector<NP>;

// src/flow.js ap.ag / ap.ah: a local binding with no reads, or whose reads all lie inside `scope`.
// With no scope, only the no-reads case holds.
bool dead_binding(const Binding* binding, JN* scope) {
  if (!is_local(binding)) return false;
  if (binding->reads.empty()) return true;
  if (!scope) return false;
  std::set<const JN*> inside;
  std::function<void(JN&)> collect = [&](JN& node) {
    inside.insert(&node);
    for_each_child(node, [&](NP& child) {
      if (child) collect(*child);
    });
  };
  collect(*scope);
  for (const JN* read : binding->reads) {
    if (!inside.count(read)) return false;
  }
  return true;
}

// src/flow.js ap.am's `j`: an assignment target that is a Name whose binding is dead.
bool dead_target(const JN& target) { return target.kind == JK::Name && dead_binding(target.binding, nullptr); }

// Pre-order over every Block, the order of the JavaScript walk (a block is processed before its
// children, and the children are the statements it keeps).
void for_each_block(JN& node, const std::function<void(JN&)>& visit) {
  if (node.kind == JK::Block) visit(node);
  for_each_child(node, [&](NP& child) {
    if (child) for_each_block(*child, visit);
  });
}

// src/flow.js ap.am over one block.
void eliminate_in_block(JN& block, Facts& facts, std::size_t& dropped, Graveyard& retired) {
  std::vector<NP> kept;
  auto retire = [&](NP& statement) { retired.push_back(std::move(statement)); };
  // Note: `retired` owns detached nodes; the JS keeps them reachable through reads and facts.
  for (NP& slot : block.list) {
    JN& s = *slot;
    switch (s.kind) {
      case JK::LocalFunction:
        if (dead_binding(s.binding, s.a.get())) {
          ++dropped;
          retire(slot);
          continue;
        }
        break;
      case JK::LocalDeclaration: {
        const std::size_t count = s.names.size();
        const bool matched = s.list.size() == count;
        std::vector<std::size_t> live;
        for (std::size_t f = 0; f < count; ++f) {
          const Binding* binding = f < s.bindings.size() ? s.bindings[f] : nullptr;
          const bool written = binding && !binding->writes.empty();
          const bool drop = !written && dead_binding(binding, matched ? s.list[f].get() : nullptr)
              && (!matched || expression_pure(s.list[f].get(), facts));
          if (drop) {
            ++dropped;
          } else {
            live.push_back(f);
          }
        }
        // src/flow.js: `d.every(E)` is only evaluated when no name is left (short-circuit order).
        if (live.empty() && (s.list.empty() || [&] {
              for (const auto& value : s.list) {
                if (!expression_pure(value.get(), facts)) return false;
              }
              return true;
            }())) {
          retire(slot);
          continue;
        }
        if (live.size() != count && matched) {
          std::vector<S> names;
          std::vector<Binding*> bindings;
          std::vector<NP> values;
          std::vector<bool> is_live(count, false);
          for (std::size_t f : live) {
            is_live[f] = true;
            names.push_back(s.names[f]);
            bindings.push_back(s.bindings[f]);
            values.push_back(std::move(s.list[f]));
          }
          for (std::size_t f = 0; f < count; ++f) {
            if (!is_live[f]) retired.push_back(std::move(s.list[f]));
          }
          s.names = std::move(names);
          s.bindings = std::move(bindings);
          s.list = std::move(values);
        } else if (live.size() != count && s.list.empty()) {
          std::vector<S> names;
          std::vector<Binding*> bindings;
          for (std::size_t f : live) {
            names.push_back(s.names[f]);
            bindings.push_back(s.bindings[f]);
          }
          s.names = std::move(names);
          s.bindings = std::move(bindings);
        }
        break;
      }
      case JK::Assignment: {
        auto& targets = s.list;
        auto& values = s.list2;
        if (targets.size() == 1 && values.size() == 1 && targets[0]->kind == JK::Name
            && values[0]->kind == JK::Name && targets[0]->binding && targets[0]->binding == values[0]->binding) {
          ++dropped;
          retire(slot);
          continue;
        }
        bool all_dead = true;
        for (const auto& target : targets) {
          if (!dead_target(*target)) {
            all_dead = false;
            break;
          }
        }
        if (all_dead) {
          bool all_pure = true;
          for (const auto& value : values) {
            if (!expression_pure(value.get(), facts)) {
              all_pure = false;
              break;
            }
          }
          if (all_pure) {
            dropped += targets.size();
            retire(slot);
            continue;
          }
          JN* call = values.size() == 1 ? bare(values[0].get()) : nullptr;
          if (call && (call->kind == JK::Call || call->kind == JK::MethodCall)) {
            dropped += targets.size();
            auto statement = std::make_unique<JN>(JK::CallStatement);
            statement->a = take_bare(values[0]);
            retire(slot);
            kept.push_back(std::move(statement));
            continue;
          }
        }
        if (targets.size() == values.size()) {
          bool any_dead = false;
          bool any_live = false;
          for (const auto& target : targets) {
            if (dead_target(*target)) {
              any_dead = true;
            } else {
              any_live = true;
            }
          }
          if (any_dead && any_live) {
            std::vector<NP> new_targets;
            std::vector<NP> new_values;
            for (std::size_t d = 0; d < targets.size(); ++d) {
              if (dead_target(*targets[d]) && expression_pure(values[d].get(), facts)) {
                ++dropped;
                retired.push_back(std::move(targets[d]));
                retired.push_back(std::move(values[d]));
              } else {
                new_targets.push_back(std::move(targets[d]));
                new_values.push_back(std::move(values[d]));
              }
            }
            targets = std::move(new_targets);
            values = std::move(new_values);
          }
        }
        break;
      }
      case JK::CallStatement:
        if (call_stable(s.a.get(), facts) && expression_pure(s.a.get(), facts)) {
          ++dropped;
          retire(slot);
          continue;
        }
        break;
      case JK::Do:
        if (s.a && s.a->list.empty()) {
          ++dropped;
          retire(slot);
          continue;
        }
        break;
      default:
        break;
    }
    kept.push_back(std::move(slot));
  }
  block.list = std::move(kept);
}

}  // namespace

std::size_t eliminate_statements(JN& chunk, Facts& facts, std::size_t& eliminated) {
  std::size_t dropped = 0;
  Graveyard retired;
  for_each_block(chunk, [&](JN& block) { eliminate_in_block(block, facts, dropped, retired); });
  eliminated += dropped;
  return dropped;
}

std::size_t merge_declarations(JN& chunk) {
  std::size_t merged = 0;
  Graveyard retired;
  for_each_block(chunk, [&](JN& block) {
    auto& list = block.list;
    for (std::size_t b = 0; b + 1 < list.size(); ++b) {
      JN& g = *list[b];
      if (g.kind != JK::LocalDeclaration || !g.list.empty()) continue;
      JN& h = *list[b + 1];
      if (h.kind != JK::Assignment) continue;
      auto& targets = h.list;
      auto& values = h.list2;
      if (targets.empty() || targets.size() != values.size()) continue;
      std::set<const Binding*> declared(g.bindings.begin(), g.bindings.end());
      bool names_declared = true;
      for (const auto& target : targets) {
        if (target->kind != JK::Name || !declared.count(target->binding)) {
          names_declared = false;
          break;
        }
      }
      if (!names_declared) continue;
      bool reads_declared = false;
      std::function<void(JN&)> scan = [&](JN& node) {
        if (node.kind == JK::Name && declared.count(node.binding)) reads_declared = true;
        for_each_child(node, [&](NP& child) {
          if (child) scan(*child);
        });
      };
      for (const auto& value : values) scan(*value);
      if (reads_declared) continue;

      std::set<const Binding*> assigned;
      for (const auto& target : targets) assigned.insert(target->binding);
      std::vector<S> left_names;
      std::vector<Binding*> left_bindings;
      for (std::size_t i = 0; i < g.bindings.size(); ++i) {
        if (assigned.count(g.bindings[i])) continue;
        left_names.push_back(g.names[i]);
        left_bindings.push_back(g.bindings[i]);
      }
      auto declaration = std::make_unique<JN>(JK::LocalDeclaration);
      for (const auto& target : targets) {
        declaration->names.push_back(target->str);
        declaration->bindings.push_back(target->binding);
      }
      for (auto& value : values) declaration->list.push_back(std::move(value));
      for (auto& target : targets) retired.push_back(std::move(target));
      NP old_declaration = std::move(list[b]);
      NP old_assignment = std::move(list[b + 1]);
      retired.push_back(std::move(old_assignment));
      std::vector<NP> segment;
      segment.push_back(std::move(declaration));
      if (!left_names.empty()) {
        JN& rest = *old_declaration;
        rest.names = std::move(left_names);
        rest.bindings = std::move(left_bindings);
        segment.push_back(std::move(old_declaration));
      } else {
        retired.push_back(std::move(old_declaration));
      }
      list.erase(list.begin() + static_cast<std::ptrdiff_t>(b), list.begin() + static_cast<std::ptrdiff_t>(b + 2));
      list.insert(list.begin() + static_cast<std::ptrdiff_t>(b), std::make_move_iterator(segment.begin()),
                  std::make_move_iterator(segment.end()));
      merged += 1;
    }
  });
  return merged;
}

std::size_t unwrap_plain_parens(JN& chunk) {
  std::size_t count = 0;
  std::function<void(NP&)> visit = [&](NP& slot) {
    for_each_child(*slot, [&](NP& child) {
      if (child) visit(child);
    });
    if (slot->kind != JK::Paren || !slot->a) return;
    const JK inner = slot->a->kind;
    const bool unwrap = inner == JK::Name || inner == JK::Paren || inner == JK::Table || inner == JK::Index
        || inner == JK::Nil || inner == JK::True || inner == JK::False || inner == JK::Number
        || inner == JK::String;
    if (!unwrap) return;
    NP expression = std::move(slot->a);
    slot = std::move(expression);
    count += 1;
  };
  // The root is a block; visit its children so that a bare root is never replaced.
  for_each_child(chunk, [&](NP& child) {
    if (child) visit(child);
  });
  return count;
}

std::size_t drop_unit_steps(JN& chunk) {
  std::size_t count = 0;
  std::function<void(JN&)> visit = [&](JN& node) {
    if (node.kind == JK::NumericFor && node.c && node.c->kind == JK::Number && node.c->num == 1) {
      node.c.reset();
      count += 1;
    }
    for_each_child(node, [&](NP& child) {
      if (child) visit(*child);
    });
  };
  visit(chunk);
  return count;
}

std::size_t rewrite_env_globals(JN& chunk) {
  // src/flow.js ap.as: the spellings of every Name with a local binding, and of every LocalFunction
  // with a local binding. A NumericFor binding is not added (the reference reads its `name` field,
  // which a numeric loop does not have).
  std::set<S> locals;
  std::function<void(JN&)> collect = [&](JN& node) {
    if ((node.kind == JK::Name || node.kind == JK::LocalFunction) && is_local(node.binding)) {
      locals.insert(node.str);
    }
    for_each_child(node, [&](NP& child) {
      if (child) collect(*child);
    });
  };
  collect(chunk);
  std::size_t count = 0;
  std::function<void(NP&)> visit = [&](NP& slot) {
    for_each_child(*slot, [&](NP& child) {
      if (child) visit(child);
    });
    JN& node = *slot;
    if (node.kind != JK::Index) return;
    JN* base = node.a.get();
    if (!base || base->kind != JK::Name || (base->binding && base->binding->kind != Binding::Kind::Global)) return;
    if (base->str != u"_ENV") return;
    JN* index = node.b.get();
    if (!index || index->kind != JK::String || !plain_identifier_public(index->str)) return;
    if (locals.count(index->str)) return;
    auto name = std::make_unique<JN>(JK::Name);
    name->str = index->str;
    slot = std::move(name);
    count += 1;
  };
  for_each_child(chunk, [&](NP& child) {
    if (child) visit(child);
  });
  return count;
}

}  // namespace js
}  // namespace prometheus
