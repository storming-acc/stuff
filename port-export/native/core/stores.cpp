#include "stores.hpp"

#include "effects.hpp"
#include "predicates.hpp"
#include "purity.hpp"
#include "scope.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <vector>

namespace prometheus {
namespace js {
namespace {

using Graveyard = std::vector<NP>;

// src/flow.js al `uninitialized(statements)`: a closure that answers whether a local is still bare
// (declared with no values and not written since) before statement index `before`. It advances a
// single cursor over the statements, reading them as they are at that moment.
class Uninitialised {
 public:
  explicit Uninitialised(std::vector<NP>& statements) : statements_(statements) {}

  bool query(const Binding* binding, std::size_t before) {
    while (cursor_ < before) {
      JN& statement = *statements_[cursor_++];
      if (statement.kind == JK::LocalDeclaration && statement.list.empty()) {
        for (const Binding* local : statement.bindings) {
          if (local) bare_.insert(local);
        }
      } else if (!bare_.empty()) {
        for (const Binding* write : collect_writes(statement, true, nullptr, nullptr)) bare_.erase(write);
      }
    }
    return bare_.count(binding) != 0;
  }

 private:
  std::vector<NP>& statements_;
  std::size_t cursor_ = 0;
  std::set<const Binding*> bare_;
};

// src/flow.js al `s`: the binding of a (possibly parenthesised) Name, or null.
const Binding* name_binding(const JN* node) {
  const JN* current = bare(node);
  if (!current || current->kind != JK::Name) return nullptr;
  return current->binding;
}

// src/flow.js al `aa` enter(Block): drops nil-assignments to bare locals within one block. The
// statement list is edited in place, as the reference does: a statement that loses every target is
// still visible to the cursor until the block is finished, and only then is it removed.
void drop_in_block(JN& block, std::size_t& removed, Graveyard& grave) {
  std::vector<NP>& statements = block.list;
  Uninitialised uninitialised(statements);
  std::vector<bool> gone(statements.size(), false);
  for (std::size_t f = 0; f < statements.size(); ++f) {
    JN& statement = *statements[f];
    const bool assignment = statement.kind == JK::Assignment;
    const std::size_t count = assignment ? statement.list.size() : 0;
    if (!assignment || count == 0 || count != statement.list2.size()) continue;
    std::set<const Binding*> seen;
    std::vector<bool> drop(count, false);
    std::size_t kept_count = 0;
    for (std::size_t c = 0; c < count; ++c) {
      const Binding* binding = name_binding(statement.list[c].get());
      if (binding && is_local(binding) && !seen.count(binding) && statement.list2[c]->kind == JK::Nil &&
          uninitialised.query(binding, f)) {
        drop[c] = true;
        removed += 1;
      }
      if (binding) seen.insert(binding);
      if (!drop[c]) kept_count += 1;
    }
    if (kept_count == count) continue;
    if (kept_count == 0) {
      gone[f] = true;  // removed after the scan; its targets stay in place until then
      continue;
    }
    std::vector<NP> old_targets = std::move(statement.list);
    std::vector<NP> old_values = std::move(statement.list2);
    statement.list.clear();
    statement.list2.clear();
    for (std::size_t c = 0; c < count; ++c) {
      if (drop[c]) {
        grave.push_back(std::move(old_targets[c]));
        grave.push_back(std::move(old_values[c]));
      } else {
        statement.list.push_back(std::move(old_targets[c]));
        statement.list2.push_back(std::move(old_values[c]));
      }
    }
  }
  std::vector<NP> rebuilt;
  for (std::size_t f = 0; f < statements.size(); ++f) {
    if (gone[f]) {
      grave.push_back(std::move(statements[f]));
    } else {
      rebuilt.push_back(std::move(statements[f]));
    }
  }
  statements = std::move(rebuilt);
}

void visit(JN& node, std::size_t& removed, Graveyard& grave) {
  if (node.kind == JK::Block) drop_in_block(node, removed, grave);
  for_each_child(node, [&](NP& child) {
    if (child) visit(*child, removed, grave);
  });
}

// src/flow.js al `ab`: a Name (not parenthesised) bound to a local that nothing reads.
bool unread_local(const JN* target) {
  if (!target || target->kind != JK::Name || !target->binding) return false;
  if (!is_local(target->binding)) return false;
  return target->binding->reads.empty();
}

// src/flow.js al `ac` enter(Block): a statement that assigns only unread locals from one call.
void discharge_in_block(JN& block, std::size_t& rewrites, Graveyard& grave) {
  for (auto& slot : block.list) {
    JN& statement = *slot;
    if (statement.kind != JK::Assignment || statement.list.empty() || statement.list2.size() != 1) continue;
    bool all_unread = true;
    for (const auto& target : statement.list) {
      if (!unread_local(target.get())) {
        all_unread = false;
        break;
      }
    }
    if (!all_unread) continue;
    // src/flow.js c.unparen: the call itself, without the parentheses around it.
    NP* call_slot = &statement.list2[0];
    while (*call_slot && (*call_slot)->kind == JK::Paren) call_slot = &(*call_slot)->a;
    if (!*call_slot || ((*call_slot)->kind != JK::Call && (*call_slot)->kind != JK::MethodCall)) continue;
    NP call = std::move(*call_slot);
    auto replacement = std::make_unique<JN>(JK::CallStatement);
    replacement->a = std::move(call);
    rewrites += 1;
    for (auto& target : statement.list) grave.push_back(std::move(target));
    grave.push_back(std::move(statement.list2[0]));  // the parentheses left behind, if any
    grave.push_back(std::move(slot));
    slot = std::move(replacement);
  }
}

void discharge_visit(JN& node, std::size_t& rewrites, Graveyard& grave) {
  if (node.kind == JK::Block) discharge_in_block(node, rewrites, grave);
  for_each_child(node, [&](NP& child) {
    if (child) discharge_visit(*child, rewrites, grave);
  });
}

// src/flow.js al `Lr` (module y, function j): a break or return outside loops, or a return inside a
// loop body; nested functions are skipped. The control-flow barrier of `overwritten`.
bool loop_body_returns(JN& node) {
  if (node.kind == JK::Function) return false;
  if (node.kind == JK::Return) return true;
  bool found = false;
  for_each_child(node, [&](NP& child) {
    if (!found && child) found = loop_body_returns(*child);
  });
  return found;
}

bool control_barrier(JN& node) {
  if (node.kind == JK::Function) return false;
  switch (node.kind) {
    case JK::While: return node.b && loop_body_returns(*node.b);
    case JK::Repeat: return node.a && loop_body_returns(*node.a);
    case JK::NumericFor: return node.d && loop_body_returns(*node.d);
    case JK::GenericFor: return node.a && loop_body_returns(*node.a);
    case JK::Break: case JK::Return: return true;
    default: break;
  }
  bool found = false;
  for_each_child(node, [&](NP& child) {
    if (!found && child) found = control_barrier(*child);
  });
  return found;
}

// src/flow.js al `o` (overwritten's unknown-call barrier): a method call, a call through something
// other than a binding, an unbound name, or a call to a local or a binding that is written. A call
// to a binding that carries functions is not a barrier.
bool unknown_call(JN& node, Writes& summary) {
  if (node.kind == JK::MethodCall) return true;
  if (node.kind == JK::Call) {
    const JN* base = bare(node.a.get());
    if (!base || base->kind != JK::Name) return true;
    const Binding* binding = base->binding;
    if (!binding) return true;
    if (!summary.carriers_of(binding).empty()) {
      // carries functions: not a barrier by itself; children are still examined
    } else if (is_local(binding) || !binding->writes.empty()) {
      return true;
    }
  }
  bool found = false;
  for_each_child(node, [&](NP& child) {
    if (!found && child) found = unknown_call(*child, summary);
  });
  return found;
}

// src/flow.js al `n`: the reads of a statement, plus the reads of every function a read binding carries.
BindingSet reads_with_carried(JN& statement, Writes& summary) {
  BindingSet reads = collect_reads(statement);
  BindingSet result = reads;
  for (const Binding* read : reads) {
    for (const JN* function : summary.carriers_of(read)) {
      for (const Binding* carried : summary.effects(function).reads) result.insert(carried);
    }
  }
  return result;
}

// src/flow.js al `overwritten`: per statement index, the mask of assignment targets that a later
// statement in the same block overwrites before any read.
std::map<std::size_t, std::vector<bool>> overwritten(std::vector<NP>& statements, Writes& summary) {
  std::set<const Binding*> killed;
  std::map<std::size_t, std::vector<bool>> result;
  for (std::size_t index = statements.size(); index-- > 0;) {
    JN& statement = *statements[index];
    if (statement.kind == JK::Assignment) {
      std::vector<const Binding*> bindings;
      for (const auto& target : statement.list) bindings.push_back(name_binding(target.get()));
      bool any = false;
      std::vector<bool> mask(bindings.size(), false);
      for (std::size_t i = 0; i < bindings.size(); ++i) {
        mask[i] = bindings[i] && killed.count(bindings[i]) != 0;
        any = any || mask[i];
      }
      if (any) result[index] = mask;
      for (const Binding* binding : bindings) {
        if (binding && is_local(binding)) killed.insert(binding);
      }
    }
    if (index == 0 || killed.empty()) continue;
    // A read on the right-hand side happens before the assignment. A control-flow or unknown-call
    // barrier makes all earlier values potentially observable.
    if (control_barrier(statement) || unknown_call(statement, summary)) {
      killed.clear();
    } else {
      for (const Binding* read : reads_with_carried(statement, summary)) killed.erase(read);
    }
  }
  return result;
}

// src/flow.js al `t`: the edit of one assignment with a dead-target mask. Returns false (and leaves
// the slot alone) when there is no edit. On an edit the result goes to `kept` and the dropped nodes
// to the graveyard.
bool edit_statement(NP& slot, const std::vector<bool>& mask, Facts& facts, std::vector<NP>& kept,
                    std::size_t& removed, Graveyard& grave) {
  JN& statement = *slot;
  const std::size_t targets = statement.list.size();
  const std::size_t values = statement.list2.size();
  const bool all_dead = std::all_of(mask.begin(), mask.end(), [](bool dead) { return dead; });
  if (all_dead) {
    const bool pure = std::all_of(statement.list2.begin(), statement.list2.end(),
                                  [&](const NP& value) { return expression_pure(value.get(), facts); });
    if (pure) {
      removed += targets;
      grave.push_back(std::move(slot));
      return true;
    }
    if (values == 1 && (statement.list2[0]->kind == JK::Call || statement.list2[0]->kind == JK::MethodCall)) {
      auto replacement = std::make_unique<JN>(JK::CallStatement);
      replacement->a = std::move(statement.list2[0]);
      removed += targets;
      for (auto& target : statement.list) grave.push_back(std::move(target));
      grave.push_back(std::move(slot));
      kept.push_back(std::move(replacement));
      return true;
    }
    return false;
  }
  if (targets != values) return false;
  std::vector<bool> drop(targets, false);
  std::size_t count = 0;
  for (std::size_t a = 0; a < targets; ++a) {
    if (mask[a] && expression_pure(statement.list2[a].get(), facts)) {
      drop[a] = true;
      count += 1;
    }
  }
  if (count == 0) return false;
  std::vector<NP> old_targets = std::move(statement.list);
  std::vector<NP> old_values = std::move(statement.list2);
  statement.list.clear();
  statement.list2.clear();
  for (std::size_t a = 0; a < targets; ++a) {
    if (drop[a]) {
      grave.push_back(std::move(old_targets[a]));
      grave.push_back(std::move(old_values[a]));
    } else {
      statement.list.push_back(std::move(old_targets[a]));
      statement.list2.push_back(std::move(old_values[a]));
    }
  }
  removed += count;
  kept.push_back(std::move(slot));
  return true;
}

}  // namespace

std::size_t drop_nil_stores(JN& chunk) {
  std::size_t removed = 0;
  Graveyard grave;  // dropped nodes live until the pass ends, as the reference still reads them
  visit(chunk, removed, grave);
  return removed;
}

// src/flow.js al `v` (Os). The analysis (write summary and purity facts) is built lazily on the first
// block with two or more statements and an assignment, before any edit.
struct DeadStoreVisit {
  JN& chunk;
  std::size_t removed = 0;
  Graveyard grave;
  std::unique_ptr<Writes> writes;
  std::unique_ptr<Facts> facts;

  void block(JN& node) {
    if (node.list.size() >= 2 &&
        std::any_of(node.list.begin(), node.list.end(), [](const NP& s) { return s->kind == JK::Assignment; })) {
      if (!writes) {
        writes = std::make_unique<Writes>(chunk, nullptr);
        facts = std::make_unique<Facts>(chunk);
      }
      const auto dead = overwritten(node.list, *writes);
      if (!dead.empty()) {
        std::vector<NP> kept;
        for (std::size_t index = 0; index < node.list.size(); ++index) {
          NP& slot = node.list[index];
          auto found = dead.find(index);
          if (found == dead.end() || !edit_statement(slot, found->second, *facts, kept, removed, grave)) {
            kept.push_back(std::move(slot));
          }
        }
        node.list = std::move(kept);
      }
    }
  }

  void visit(JN& node) {
    if (node.kind == JK::Block) block(node);
    for_each_child(node, [&](NP& child) {
      if (child) visit(*child);
    });
  }
};

std::size_t discharge_calls(JN& chunk) {
  std::size_t rewrites = 0;
  Graveyard grave;
  discharge_visit(chunk, rewrites, grave);
  return rewrites;
}

std::size_t dead_stores(JN& chunk) {
  DeadStoreVisit visit_state{chunk};
  visit_state.visit(chunk);
  return visit_state.removed;
}

}  // namespace js
}  // namespace prometheus
