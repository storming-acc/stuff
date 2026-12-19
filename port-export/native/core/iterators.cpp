#include "iterators.hpp"

#include "predicates.hpp"
#include "scope.hpp"

#include <functional>
#include <memory>
#include <set>
#include <vector>

namespace prometheus {
namespace js {
namespace {

constexpr std::size_t kIteratorArity = 3;  // src/flow.js az.n

// src/flow.js az.TABLES (module ak): the standard tables whose functions are iterators.
bool standard_table(const S& name) {
  static const std::set<S> tables = {u"math", u"string", u"table", u"debug", u"os",
                                     u"coroutine", u"bit", u"bit32", u"utf8", u"jit"};
  return tables.count(name) > 0;
}

// src/flow.js y.jn (module y, `h`): a truthy constant (true, number, string, table, function).
bool always_truthy(const JN* node) {
  const JN* value = bare(node);
  if (!value) return false;
  switch (value->kind) {
    case JK::True: case JK::Number: case JK::String: case JK::Table: case JK::Function: return true;
    default: return false;
  }
}

// src/flow.js az.m: the padding of an iterator's values. A null entry (`null` in the reference) can
// never match; an absent slot is nil.
struct Pad {
  bool null_entry;
  JK kind;
  double number;
};

const std::vector<Pad>* iterator_padding(const S& name) {
  static const std::vector<Pad> ipairs = {{true, JK::Nil, 0}, {true, JK::Nil, 0}, {false, JK::Number, 0}};
  static const std::vector<Pad> pairs = {{true, JK::Nil, 0}, {true, JK::Nil, 0}, {false, JK::Nil, 0}};
  static const std::vector<Pad> single = {{true, JK::Nil, 0}};
  if (name == u"ipairs") return &ipairs;
  if (name == u"pairs") return &pairs;
  if (name == u"gmatch" || name == u"gfind" || name == u"lines") return &single;
  return nullptr;
}

// src/flow.js az.p: the name of a call's global callee, or the function name of a standard table.
bool iterator_name(const JN* call, S& out) {
  if (!call || call->kind != JK::Call) return false;
  const JN* callee = bare(call->a.get());
  if (!callee) return false;
  auto global = [](const JN* node) { return node && node->kind == JK::Name && !is_local(node->binding); };
  if (global(callee)) {
    out = callee->str;
    return true;
  }
  if (callee->kind != JK::Index) return false;
  const JN* base = bare(callee->a.get());
  if (!global(base) || !standard_table(base->str)) return false;
  const JN* key = callee->b.get();
  if (!key || key->kind != JK::String) return false;
  out = key->str;
  return true;
}

// src/flow.js az.q: an explist value matches a padding entry (same kind, and the same number).
bool matches(const JN* expression, const Pad& pad) {
  const JN* value = bare(expression);
  if (!value || value->kind != pad.kind) return false;
  return value->kind != JK::Number || value->num == pad.number;
}

// src/flow.js az.r: the explist of the loop supplies `variables` values for the call.
bool supplies(const JN& loop, const JN& call, std::size_t variables) {
  const std::size_t values = loop.list.size();
  if (values < variables || values > kIteratorArity) return false;
  if (values == kIteratorArity && variables == kIteratorArity) return true;
  S name;
  if (!iterator_name(&call, name)) return false;
  const std::vector<Pad>* padding = iterator_padding(name);
  if (!padding) return false;
  for (std::size_t a = variables; a < kIteratorArity; ++a) {
    const Pad pad = a < padding->size() ? (*padding)[a] : Pad{false, JK::Nil, 0};
    if (pad.null_entry) return false;
    if (a < values) {
      if (!matches(loop.list[a].get(), pad)) return false;
    } else if (pad.kind != JK::Nil) {
      return false;
    }
  }
  return true;
}

struct Iterator {
  JN* block;
  JN* declaration;
  JN* loop;
  JN* call;
};

// src/flow.js az.u: candidates in walk order, judged against the unchanged tree.
void collect_iterators(JN& node, std::vector<Iterator>& out) {
  if (node.kind == JK::Block) {
    for (std::size_t f = 0; f + 1 < node.list.size(); ++f) {
      JN& declaration = *node.list[f];
      JN& loop = *node.list[f + 1];
      if (declaration.kind != JK::LocalDeclaration || loop.kind != JK::GenericFor) continue;
      if (declaration.list.size() != 1) continue;
      const JN* call = bare(declaration.list[0].get());
      if (!call || (call->kind != JK::Call && call->kind != JK::MethodCall && call->kind != JK::Vararg)) continue;
      // Every declared name is a local with no writes, read once, and the loop reads them in order.
      const std::size_t variables = declaration.bindings.size();
      if (variables == 0 || declaration.names.size() != variables || loop.list.size() < variables) continue;
      bool ordered = true;
      for (std::size_t i = 0; i < variables && ordered; ++i) {
        const Binding* binding = declaration.bindings[i];
        if (!is_local(binding) || !binding->writes.empty() || binding->reads.size() != 1) {
          ordered = false;
        } else {
          ordered = bare(loop.list[i].get()) == binding->reads[0];
        }
      }
      if (!ordered || !supplies(loop, *call, variables)) continue;
      out.push_back(Iterator{&node, &declaration, &loop, const_cast<JN*>(call)});
    }
  }
  for_each_child(node, [&](NP& child) { collect_iterators(*child, out); });
}

// Breaks: a block of exactly one `break` (src/flow.js az.b).
bool only_break(const JN* block) {
  return block && block->list.size() == 1 && block->list[0]->kind == JK::Break;
}

}  // namespace

std::size_t iterator_loops(JN& chunk) {
  std::vector<Iterator> found;
  collect_iterators(chunk, found);
  if (found.empty()) return 0;
  for (Iterator& candidate : found) {
    JN& declaration = *candidate.declaration;
    NP call = take_bare(declaration.list[0]);
    candidate.loop->list.clear();
    candidate.loop->list.push_back(std::move(call));
  }
  // The declarations leave their blocks (src/flow.js filters each block by identity).
  std::set<const JN*> gone;
  for (const Iterator& candidate : found) gone.insert(candidate.declaration);
  std::set<JN*> blocks;
  for (const Iterator& candidate : found) blocks.insert(candidate.block);
  for (JN* block : blocks) {
    std::vector<NP> kept;
    for (NP& statement : block->list) {
      if (!gone.count(statement.get())) kept.push_back(std::move(statement));
    }
    block->list = std::move(kept);
  }
  return found.size();
}

std::size_t negated_loop_tests(JN& chunk) {
  std::size_t count = 0;
  std::function<void(JN&)> visit = [&](JN& node) {
    if (node.kind == JK::While && always_truthy(node.a.get()) && node.b && node.b->list.size() == 1 &&
        node.b->list[0]->kind == JK::If) {
      JN& branch = *node.b->list[0];
      // Only `if c then ... else ... end` with no elseif, and exactly one side a lone `break`.
      if (branch.elifs.empty() && branch.els) {
        const bool break_else = only_break(branch.els.get()) && !only_break(branch.b.get());
        const bool break_then = only_break(branch.b.get()) && !only_break(branch.els.get());
        if (break_else || break_then) {
          NP condition = std::move(branch.a);
          if (break_else) {
            node.b = std::move(branch.b);
          } else {
            // `if c then break else body end` runs body while not c.
            if (condition->kind == JK::Unary && condition->str == u"not") {
              NP inner = std::move(condition->a);
              condition = std::move(inner);
            } else {
              auto negation = std::make_unique<JN>(JK::Unary);
              negation->str = u"not";
              negation->a = std::move(condition);
              condition = std::move(negation);
            }
            node.b = std::move(branch.els);
          }
          node.a = std::move(condition);
          count += 1;
        }
      }
    }
    for_each_child(node, [&](NP& child) { visit(*child); });
  };
  visit(chunk);
  return count;
}

}  // namespace js
}  // namespace prometheus
