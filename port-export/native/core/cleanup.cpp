#include "cleanup.hpp"

#include "lua_value.hpp"
#include "scope.hpp"

#include <algorithm>
#include <cctype>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

// Port of src/flow.js 05-if (module `z`) and the helpers of module `y` (diverges, zn, bare, Lr).
// Field names follow the lowering in format.cpp: If a=condition b=body elifs=(condition, body)
// els=else; While a=condition b=body; Repeat a=body b=condition; NumericFor d=body;
// GenericFor a=body; Function a=body; Call a=callee list=args; MethodCall a=base str=method.
// The JavaScript `Goto` statement has no counterpart: the C++ parser rejects it.

namespace prometheus {
namespace js {
namespace {

using lua::truthiness;

// ---------------------------------------------------------------- module y helpers

// y.bare: strips parentheses.
const JN* bare(const JN* node) {
  while (node && node->kind == JK::Paren) node = node->a.get();
  return node;
}

// y.jn: literal-like expressions that are always truthy (the JavaScript set g).
bool always_truthy_literal(const JN* node) {
  if (!node) return false;
  if (node->kind == JK::Paren) return always_truthy_literal(node->a.get());
  return node->kind == JK::True || node->kind == JK::Number || node->kind == JK::String
    || node->kind == JK::Table || node->kind == JK::Function;
}

// y.Lr: a loop body whose nested statements can return (not counting nested functions).
bool contains_return(const JN& node) {
  if (node.kind == JK::Function) return false;
  if (node.kind == JK::Return) return true;
  bool found = false;
  for_each_child(const_cast<JN&>(node), [&](NP& child) {
    if (!found && contains_return(*child)) found = true;
  });
  return found;
}

// y.Lr: a loop body that can leave the enclosing loop with break or return.
bool exits_loop_body(const JN& body) {
  bool found = false;
  std::function<void(const JN&)> visit = [&](const JN& current) {
    if (found || current.kind == JK::Function) return;
    if (current.kind == JK::While || current.kind == JK::Repeat || current.kind == JK::NumericFor
        || current.kind == JK::GenericFor) {
      // Nested loops: only a return inside them escapes the outer loop; their breaks do not.
      const JN* inner = current.kind == JK::While ? current.b.get()
        : current.kind == JK::NumericFor ? current.d.get() : current.a.get();
      if (inner && contains_return(*inner)) found = true;
      return;
    }
    if (current.kind == JK::Break || current.kind == JK::Return) {
      found = true;
      return;
    }
    for_each_child(const_cast<JN&>(current), [&](NP& child) { visit(*child); });
  };
  visit(body);
  return found;
}

bool block_diverges(const JN* block, int depth = 0);
bool statement_diverges(const JN* node, int depth = 0);

// y.k: a call to a global `error`, or to a function literal whose body diverges.
bool call_diverges(const JN* expression, int depth) {
  const JN* call = bare(expression);
  if (!call || call->kind != JK::Call) return false;
  const JN* base = bare(call->a.get());
  if (!base) return false;
  if (base->kind == JK::Name && !base->binding && base->str == u"error") return true;
  if (base->kind == JK::Function) return block_diverges(base->a.get(), depth + 1);
  return false;
}

// y.m: diverges(statement, depth).
bool statement_diverges(const JN* node, int depth) {
  if (!node || depth > 48) return false;
  switch (node->kind) {
    case JK::While:
      return always_truthy_literal(node->a.get()) && !exits_loop_body(*node->b);
    case JK::Repeat:
      return block_diverges(node->a.get(), depth + 1)
        || (node->b && node->b->kind == JK::False && !exits_loop_body(*node->a));
    case JK::Do:
      return block_diverges(node->a.get(), depth + 1);
    case JK::Return:
      return node->list.size() == 1 && call_diverges(node->list[0].get(), depth);
    case JK::CallStatement:
      return call_diverges(node->a.get(), depth);
    case JK::If: {
      if (!node->els || !block_diverges(node->b.get(), depth + 1)) return false;
      for (const auto& clause : node->elifs) {
        if (!block_diverges(clause.second.get(), depth + 1)) return false;
      }
      return block_diverges(node->els.get(), depth + 1);
    }
    default:
      return false;
  }
}

// y.zn: a block diverges when one of its statements does.
bool block_diverges(const JN* block, int depth) {
  if (!block || depth > 48) return false;
  return std::any_of(block->list.begin(), block->list.end(),
                     [&](const NP& statement) { return statement_diverges(statement.get(), depth + 1); });
}

// 05-if n(): an expression with no side effects. Missing expressions count as safe.
bool side_effect_free(const JN* expression) {
  const JN* node = bare(expression);
  if (!node) return true;
  switch (node->kind) {
    case JK::Name: case JK::Nil: case JK::True: case JK::False: case JK::Number: case JK::String: case JK::Vararg:
      return true;
    case JK::Unary: return side_effect_free(node->a.get());
    case JK::Binary: return side_effect_free(node->a.get()) && side_effect_free(node->b.get());
    default: return false;
  }
}

// 05-if D(): a Name with no binding or with the global binding.
bool global_name(const JN* node) { return is_global_name(node); }

// ---------------------------------------------------------------- rewrites

// o(): a synthetic Do wrapper, flattened later by u().
NP wrap_block(NP block) {
  auto out = std::make_unique<JN>(JK::Do);
  out->a = std::move(block);
  out->qs = true;
  return out;
}

NP empty_block() { return std::make_unique<JN>(JK::Block); }

// /tamper/i over the string value. Only ASCII letters can spell "tamper", so folding ASCII is exact.
bool mentions_tamper(const S& text) {
  std::string folded;
  for (char16_t c : text) {
    if (c < 0x80) folded.push_back(static_cast<char>(std::tolower(static_cast<int>(c))));
  }
  return folded.find("tamper") != std::string::npos;
}

// v(): an integrity guard. The earlier statements must mention tamper and set the guard name to
// true. The elseif list must be empty, and the else block must be empty or diverge. (The reference
// binds its `zn` helper to the name `i` here, so `!i(a.e)` tests "else does not diverge".)
bool guard_statement(const JN& node, const std::vector<NP>& statements, std::size_t index) {
  if (node.kind != JK::If || !node.elifs.empty()) return false;
  if (node.els && !node.els->list.empty() && !block_diverges(node.els.get())) return false;
  const JN* condition = bare(node.a.get());
  if (!condition || condition->kind != JK::Name) return false;
  const S name = condition->str;
  const Binding* binding = condition->binding;
  bool tamper = false;
  bool disabled = false;
  for (std::size_t i = 0; i < index; ++i) {
    std::function<void(const JN&)> visit = [&](const JN& current) {
      if (current.kind == JK::String && mentions_tamper(current.str)) tamper = true;
      if (current.kind == JK::Call && current.a && current.a->kind == JK::Name && current.a->str == u"error"
          && !current.list.empty() && current.list[0]->kind == JK::String && mentions_tamper(current.list[0]->str)) {
        tamper = true;
      }
      if (current.kind == JK::Assignment) {
        for (std::size_t t = 0; t < current.list.size(); ++t) {
          const JN* target = bare(current.list[t].get());
          if (!target || target->kind != JK::Name) continue;
          if (!(target->str == name || (binding && target->binding == binding))) continue;
          const JN* value = t < current.list2.size() ? current.list2[t].get() : nullptr;
          if (value && (value->kind == JK::True || truthiness(value) == std::optional<bool>(true))) disabled = true;
        }
      }
      for_each_child(const_cast<JN&>(current), [&](NP& child) { visit(*child); });
    };
    visit(*statements[i]);
  }
  return tamper && disabled;
}

// p(): `if c then A else B end` where exactly one branch falls through becomes that branch.
NP fold_guard(JN& node, CleanupCounts& counts) {
  if (!node.els) return nullptr;
  std::vector<const JN*> conditions{node.a.get()};
  std::vector<const JN*> bodies{node.b.get()};
  for (const auto& clause : node.elifs) {
    conditions.push_back(clause.first.get());
    bodies.push_back(clause.second.get());
  }
  for (const JN* condition : conditions) {
    if (!side_effect_free(condition)) return nullptr;
  }
  std::vector<bool> clause_diverges;
  for (const JN* body : bodies) clause_diverges.push_back(block_diverges(body));
  const bool else_diverges = block_diverges(node.els.get());
  std::size_t falls = else_diverges ? 0 : 1;
  for (bool diverges : clause_diverges) {
    if (!diverges) falls += 1;
  }
  if (falls != 1) return nullptr;
  counts.guards += 1;
  if (!else_diverges) return wrap_block(std::move(node.els));
  std::size_t taken = 0;
  while (clause_diverges[taken]) taken += 1;
  NP body = taken == 0 ? std::move(node.b) : std::move(node.elifs[taken - 1].second);
  return wrap_block(std::move(body));
}

// t(): constant conditions. False clauses are dropped and the first always-true clause ends the chain.
NP fold_constant(JN& node, CleanupCounts& counts) {
  struct Clause { NP* condition; NP* body; };
  std::vector<Clause> all{{&node.a, &node.b}};
  for (auto& clause : node.elifs) all.push_back({&clause.first, &clause.second});
  std::vector<Clause> kept;
  const Clause* taken = nullptr;
  for (const auto& clause : all) {
    const auto value = truthiness(clause.condition->get());
    if (value == std::optional<bool>(false)) continue;
    if (value == std::optional<bool>(true)) {
      taken = &clause;
      break;
    }
    kept.push_back(clause);
  }
  const std::size_t removed = all.size() - kept.size() - (taken ? 1 : 0);
  if (!taken && removed == 0) return nullptr;
  counts.constants += 1;
  // Move every part out first; the caller overwrites this node afterwards.
  std::vector<std::pair<NP, NP>> kept_parts;
  for (auto& clause : kept) kept_parts.emplace_back(std::move(*clause.condition), std::move(*clause.body));
  NP else_block = taken ? std::move(*taken->body) : std::move(node.els);
  if (kept_parts.empty()) {
    if (!else_block) else_block = empty_block();
    return wrap_block(std::move(else_block));
  }
  auto out = std::make_unique<JN>(JK::If);
  out->a = std::move(kept_parts[0].first);
  out->b = std::move(kept_parts[0].second);
  for (std::size_t i = 1; i < kept_parts.size(); ++i) out->elifs.push_back(std::move(kept_parts[i]));
  out->els = std::move(else_block);
  return out;
}

// r(): `("...")` :gsub("...", function() <global> = ... end) watermark statement.
bool gsub_watermark(const JN& statement) {
  if (statement.kind != JK::CallStatement) return false;
  const JN* call = bare(statement.a.get());
  if (!call || call->kind != JK::MethodCall || call->str != u"gsub") return false;
  const JN* base = bare(call->a.get());
  if (!base || base->kind != JK::String || call->list.size() != 2) return false;
  const JN* pattern = bare(call->list[0].get());
  if (!pattern || pattern->kind != JK::String) return false;
  const JN* replacement = bare(call->list[1].get());
  if (!replacement || replacement->kind != JK::Function) return false;
  const JN* body = replacement->a.get();
  if (!body || body->list.size() != 1 || body->list[0]->kind != JK::Assignment) return false;
  const JN& assignment = *body->list[0];
  return assignment.list.size() == 1 && global_name(assignment.list[0].get());
}

// s(): `if <global> ~= "..." then return end` watermark. Its else block is kept.
bool compare_watermark(const JN& node) {
  if (node.kind != JK::If || !node.elifs.empty()) return false;
  if (!node.b || node.b->list.size() != 1) return false;
  const JN& ret = *node.b->list[0];
  if (ret.kind != JK::Return || !ret.list.empty()) return false;
  const JN* condition = bare(node.a.get());
  if (!condition || condition->kind != JK::Binary || condition->str != u"~=") return false;
  const JN* lhs = bare(condition->a.get());
  const JN* rhs = bare(condition->b.get());
  const bool name_side = global_name(lhs) || global_name(rhs);
  const bool string_side = (lhs && lhs->kind == JK::String) || (rhs && rhs->kind == JK::String);
  return name_side && string_side;
}

// w(): per-block cleanup. Decisions read the original statement list; the new list is built after.
void clean_block(JN& block, CleanupCounts& counts) {
  enum class Action { Keep, Drop, Splice, Unwrap };
  std::vector<NP>& statements = block.list;
  std::vector<Action> actions(statements.size(), Action::Keep);
  for (std::size_t e = 0; e < statements.size(); ++e) {
    const JN& statement = *statements[e];
    if (guard_statement(statement, statements, e)) {
      counts.guards += 1;
      actions[e] = Action::Splice;
    } else if (statement.kind == JK::Repeat && statement.a && statement.a->list.empty()
               && side_effect_free(statement.b.get())) {
      counts.loops += 1;
      actions[e] = Action::Drop;
    } else if (statement.kind == JK::While && truthiness(statement.a.get()) == std::optional<bool>(false)) {
      counts.loops += 1;
      actions[e] = Action::Drop;
    } else if (gsub_watermark(statement)) {
      counts.watermarks += 1;
      actions[e] = Action::Drop;
    } else if (compare_watermark(statement)) {
      counts.watermarks += 1;
      actions[e] = Action::Unwrap;
    }
  }
  std::vector<NP> kept;
  for (std::size_t e = 0; e < statements.size(); ++e) {
    switch (actions[e]) {
      case Action::Keep:
        kept.push_back(std::move(statements[e]));
        break;
      case Action::Drop:
        break;
      case Action::Splice: {
        NP body = std::move(statements[e]->b);
        if (body) {
          for (auto& inner : body->list) kept.push_back(std::move(inner));
        }
        break;
      }
      case Action::Unwrap:
        if (statements[e]->els) kept.push_back(wrap_block(std::move(statements[e]->els)));
        break;
    }
  }
  block.list = std::move(kept);
}

// u(): flattens synthetic Do wrappers one level into their parent block.
void flatten_wrappers(JN& block) {
  std::vector<NP> out;
  for (auto& statement : block.list) {
    if (statement->kind == JK::Do && statement->qs) {
      if (statement->a) {
        for (auto& inner : statement->a->list) out.push_back(std::move(inner));
      }
    } else {
      out.push_back(std::move(statement));
    }
  }
  block.list = std::move(out);
}

// x(): statements after a return, break or diverging statement are unreachable.
void trim_unreachable(JN& block, CleanupCounts& counts) {
  for (std::size_t d = 0; d < block.list.size(); ++d) {
    const JN& statement = *block.list[d];
    if ((statement.kind == JK::Return || statement.kind == JK::Break || statement_diverges(&statement))
        && d + 1 < block.list.size()) {
      counts.unreachable += block.list.size() - d - 1;
      block.list.resize(d + 1);
      break;
    }
  }
}

// Visits every block in pre-order: the block is handled before its children, as in walk().
void for_each_block(JN& node, const std::function<void(JN&)>& apply) {
  if (node.kind == JK::Block) apply(node);
  for_each_child(node, [&](NP& child) { for_each_block(*child, apply); });
}

// Post-order replacement of If nodes (the callback of transform() in 05-if).
struct IfRewriter {
  CleanupCounts& counts;
  void operator()(NP& slot) {
    if (slot->kind != JK::If) return;
    NP replaced = fold_constant(*slot, counts);
    if (!replaced) replaced = fold_guard(*slot, counts);
    if (replaced) slot = std::move(replaced);
  }
};

}  // namespace

CleanupCounts cleanup_if(JN& block) {
  CleanupCounts counts;
  Resolution resolution;
  for (int iteration = 0; iteration < 16; ++iteration) {
    const CleanupCounts before = counts;
    resolution = resolve(block);  // a.resolve() in the reference, once per iteration
    IfRewriter rewrite{counts};
    for_each_child(block, [&](NP& child) { js::transform(child, rewrite); });
    for_each_block(block, [&](JN& node) { flatten_wrappers(node); });
    for_each_block(block, [&](JN& node) { clean_block(node, counts); });
    for_each_block(block, [&](JN& node) { trim_unreachable(node, counts); });
    const bool changed = counts.guards != before.guards || counts.constants != before.constants
      || counts.loops != before.loops || counts.watermarks != before.watermarks
      || counts.unreachable != before.unreachable;
    if (!changed) break;
  }
  detach_bindings(block);
  return counts;
}

}  // namespace js
}  // namespace prometheus
