#include "idioms.hpp"

#include "passes.hpp"
#include "predicates.hpp"
#include "scope.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace prometheus {
namespace js {
namespace {

using Graveyard = std::vector<NP>;
using NameSet = std::set<const Binding*>;
using Stmts = std::vector<NP>;

// ---------------------------------------------------------------- node builders (src/flow.js module e)

NP make(JK kind) { return std::make_unique<JN>(kind); }

NP make_name(const S& name) {
  NP out = make(JK::Name);
  out->str = name;
  return out;
}

NP make_number(double value) {
  NP out = make(JK::Number);
  out->num = value;
  return out;
}

NP make_binary(const S& op, NP lhs, NP rhs) {
  NP out = make(JK::Binary);
  out->str = op;
  out->a = std::move(lhs);
  out->b = std::move(rhs);
  return out;
}

NP make_block(std::vector<NP> statements = {}) {
  NP out = make(JK::Block);
  out->list = std::move(statements);
  return out;
}

NP make_empty_do() {
  NP out = make(JK::Do);
  out->a = make_block();
  return out;
}

NP make_assignment(std::vector<NP> targets, std::vector<NP> values) {
  NP out = make(JK::Assignment);
  out->list = std::move(targets);
  out->list2 = std::move(values);
  return out;
}

NP make_call(NP callee, std::vector<NP> args) {
  NP out = make(JK::Call);
  out->a = std::move(callee);
  out->list = std::move(args);
  return out;
}

NP make_method(NP base, const S& method, std::vector<NP> args) {
  NP out = make(JK::MethodCall);
  out->a = std::move(base);
  out->str = method;
  out->list = std::move(args);
  return out;
}

// src/flow.js ax: deep copy that keeps the resolved bindings.
NP clone(const JN& node) {
  NP out = make(node.kind);
  out->str = node.str;
  out->num = node.num;
  out->w = node.w;
  out->ee = node.ee;
  out->ekey = node.ekey;
  out->qs = node.qs;
  out->names = node.names;
  out->binding = node.binding;
  out->bindings = node.bindings;
  if (node.a) out->a = clone(*node.a);
  if (node.b) out->b = clone(*node.b);
  if (node.c) out->c = clone(*node.c);
  if (node.d) out->d = clone(*node.d);
  if (node.els) out->els = clone(*node.els);
  for (const auto& child : node.list) out->list.push_back(child ? clone(*child) : nullptr);
  for (const auto& child : node.list2) out->list2.push_back(child ? clone(*child) : nullptr);
  for (const auto& clause : node.elifs) {
    out->elifs.emplace_back(clause.first ? clone(*clause.first) : nullptr, clause.second ? clone(*clause.second) : nullptr);
  }
  return out;
}

// ---------------------------------------------------------------- traversal helpers

template <class F>
void preorder(JN& node, F&& fn) {
  fn(node);
  for_each_child(node, [&](NP& child) {
    if (child) preorder(*child, fn);
  });
}

// src/flow.js ax-style child rewrite for a root that is not itself replaced.
template <class F>
void transform_children(JN& root, F& replace) {
  for_each_child(root, [&](NP& child) {
    if (child) transform(child, replace);
  });
}

void retire(NP& slot, Graveyard& grave) {
  if (slot) grave.push_back(std::move(slot));
}

void replace_statement(Stmts& list, std::size_t index, NP replacement, Graveyard& grave) {
  retire(list[index], grave);
  list[index] = std::move(replacement);
}

// ---------------------------------------------------------------- expression predicates

// src/flow.js y.bare on a possibly-null node (the parenthesised expression).
JN* bare_of(JN* node) { return bare(node); }

// The slot holding the bare expression (strips parentheses), so it can be moved out.
NP* bare_slot(NP& slot) {
  NP* current = &slot;
  while (*current && (*current)->kind == JK::Paren) current = &(*current)->a;
  return current;
}

// src/flow.js ao.o: the bare Name node (regardless of binding).
JN* name_of(JN* node) {
  JN* out = bare(node);
  return out && out->kind == JK::Name ? out : nullptr;
}

// src/flow.js ao.Y (module e): Nil, True, False, Number, String.
bool is_literal(const JN* node) {
  if (!node) return false;
  switch (node->kind) {
    case JK::Nil: case JK::True: case JK::False: case JK::Number: case JK::String: return true;
    default: return false;
  }
}

// src/flow.js ao.d (module e): Call, MethodCall or Vararg (no parentheses stripped).
bool is_multi(const JN* node) {
  return node && (node->kind == JK::Call || node->kind == JK::MethodCall || node->kind == JK::Vararg);
}

// src/flow.js y.h (module y, exported as jn): a truthy literal value through parentheses.
bool is_truthy_value(const JN* node) {
  if (!node) return false;
  if (node->kind == JK::Paren) return is_truthy_value(node->a.get());
  switch (node->kind) {
    case JK::True: case JK::Number: case JK::String: case JK::Table: case JK::Function: return true;
    default: return false;
  }
}

// src/flow.js ao.n: the two expressions are the same bare reference or the same constant.
bool same_expr(const JN* a, const JN* b) {
  const JN* x = bare(a);
  const JN* y = bare(b);
  if (!x || !y || x->kind != y->kind) return false;
  switch (x->kind) {
    case JK::Name: return x->binding ? x->binding == y->binding : x->str == y->str;
    case JK::Number: return x->num == y->num;
    case JK::String: return x->str == y->str;
    case JK::Nil: case JK::True: case JK::False: return true;
    default: return false;
  }
}

// src/flow.js ao.Ls-style binding of a Name (null for any other node).
const Binding* binding_of(const JN* node) {
  return node && node->kind == JK::Name ? node->binding : nullptr;
}

// src/flow.js ao.ap/ao: a global (or _ENV./_G.) name `name`.
bool global_name(const JN* a, const S& name) {
  const JN* c = bare(a);
  if (!c) return false;
  if (c->kind == JK::Name) {
    return c->str == name && (!c->binding || c->binding->kind == Binding::Kind::Global);
  }
  if (c->kind != JK::Index) return false;
  const JN* key = bare(c->b.get());
  if (!key || key->kind != JK::String || key->str != name) return false;
  const JN* base = bare(c->a.get());
  if (!base || base->kind != JK::Name || (base->binding && base->binding->kind != Binding::Kind::Global)) return false;
  return base->str == u"_ENV" || base->str == u"_G";
}

// src/flow.js ap: `unpack` or `table.unpack`.
bool unpack_callee(const JN* a) {
  if (global_name(a, u"unpack")) return true;
  const JN* b = bare(a);
  if (!b || b->kind != JK::Index) return false;
  const JN* key = bare(b->b.get());
  if (!key || key->kind != JK::String || key->str != u"unpack") return false;
  return global_name(b->a.get(), u"table");
}

// src/flow.js ao.ap applied to a call: `unpack(x)` with exactly one argument gives x.
JN* unpack_argument(JN& call) {
  if (call.kind != JK::Call || !unpack_callee(call.a.get())) return nullptr;
  return call.list.size() == 1 ? call.list[0].get() : nullptr;
}

// src/flow.js ao.Ds-style single assignment with a bound Name target (src/flow.js `ac`).
struct Assign1 {
  JN* target;
  JN* value;
};

std::optional<Assign1> assign1(JN* statement) {
  if (!statement || statement->kind != JK::Assignment) return std::nullopt;
  if (statement->list.size() != 1 || statement->list2.size() != 1) return std::nullopt;
  JN* target = name_of(statement->list[0].get());
  if (!target || !target->binding) return std::nullopt;
  return Assign1{target, statement->list2[0].get()};
}

// src/flow.js ai: the expression slot items of a positional table literal (ay); null otherwise.
std::optional<std::vector<NP*>> table_items(JN* expression) {
  JN* table = bare(expression);
  if (!table || table->kind != JK::Table || table->list.empty()) return std::nullopt;
  std::vector<NP*> out;
  for (auto& entry : table->list) {
    if (entry->ekey) return std::nullopt;
    out.push_back(&entry->b);
  }
  return out;
}

// src/flow.js bb: a bare Name or a literal.
bool simple_operand(const JN* node) {
  const JN* b = bare(node);
  return b && (b->kind == JK::Name || is_literal(b));
}

// src/flow.js bc: all but the last value simple, the last multi-valued.
bool simple_then_multi(const std::vector<JN*>& values) {
  if (values.empty() || !is_multi(values.back())) return false;
  for (std::size_t i = 0; i + 1 < values.size(); ++i) {
    if (!simple_operand(values[i])) return false;
  }
  return true;
}

// src/flow.js ai (writer scans): the bindings a statement writes (assignment targets, local and
// for declarations), anywhere inside it.
void writes_into(JN& root, NameSet& out) {
  std::function<void(JN&)> visit = [&](JN& node) {
    if (node.kind == JK::Assignment) {
      for (const auto& target : node.list) {
        const JN* name = bare(target.get());
        if (name && name->kind == JK::Name && name->binding) out.insert(name->binding);
      }
    } else if (node.kind == JK::LocalDeclaration) {
      for (const Binding* binding : node.bindings) {
        if (binding) out.insert(binding);
      }
    } else if (node.kind == JK::NumericFor) {
      if (node.binding) out.insert(node.binding);
    } else if (node.kind == JK::GenericFor) {
      for (const Binding* binding : node.bindings) {
        if (binding) out.insert(binding);
      }
    }
    for_each_child(node, [&](NP& child) {
      if (child) visit(*child);
    });
  };
  visit(root);
}

NameSet writes_of(JN& root) {
  NameSet out;
  writes_into(root, out);
  return out;
}

NameSet writes_of_list(const std::vector<JN*>& statements) {
  NameSet out;
  for (JN* statement : statements) writes_into(*statement, out);
  return out;
}

// src/flow.js ao.u: the subtree mentions the binding.
bool mentions(JN& root, const Binding* binding) {
  bool found = false;
  preorder(root, [&](JN& node) {
    if (node.kind == JK::Name && node.binding == binding) found = true;
  });
  return found;
}

bool mentions_list(const std::vector<JN*>& statements, const Binding* binding) {
  for (JN* statement : statements) {
    if (mentions(*statement, binding)) return true;
  }
  return false;
}

// src/flow.js ao.aq: every binding a subtree names.
NameSet names_in(JN& root) {
  NameSet out;
  preorder(root, [&](JN& node) {
    if (node.kind == JK::Name && node.binding) out.insert(node.binding);
  });
  return out;
}

// src/flow.js ao.ag: reads of the binding (Name nodes that are not assignment targets).
int reads_in(JN& root, const Binding* binding) {
  std::set<const JN*> targets;
  int count = 0;
  preorder(root, [&](JN& node) {
    if (node.kind == JK::Assignment) {
      for (const auto& target : node.list) {
        const JN* name = bare(target.get());
        if (name && name->kind == JK::Name) targets.insert(name);
      }
    }
    if (node.kind == JK::Name && node.binding == binding && !targets.count(&node)) count += 1;
  });
  return count;
}

// src/flow.js ao.ah: writes of the binding (assignment targets, declarations with values, loop
// variables).
int writes_in(JN& root, const Binding* binding) {
  int count = 0;
  preorder(root, [&](JN& node) {
    if (node.kind == JK::Assignment) {
      for (const auto& target : node.list) {
        const JN* name = bare(target.get());
        if (name && name->kind == JK::Name && name->binding == binding) count += 1;
      }
    } else if (node.kind == JK::LocalDeclaration) {
      if (!node.list.empty()) {
        for (const Binding* declared : node.bindings) {
          if (declared == binding) count += 1;
        }
      }
    } else if (node.kind == JK::NumericFor) {
      if (node.binding == binding) count += 1;
    } else if (node.kind == JK::GenericFor) {
      for (const Binding* declared : node.bindings) {
        if (declared == binding) count += 1;
      }
    }
  });
  return count;
}

// src/flow.js ao.af: reads (Name nodes that are not targets) and writes (statements) per binding.
struct Usage {
  std::map<const Binding*, std::vector<JN*>> reads;
  std::map<const Binding*, std::vector<JN*>> writes;

  std::size_t read_count(const Binding* binding) const {
    const auto found = reads.find(binding);
    return found == reads.end() ? 0 : found->second.size();
  }
  std::size_t write_count(const Binding* binding) const {
    const auto found = writes.find(binding);
    return found == writes.end() ? 0 : found->second.size();
  }
};

std::shared_ptr<Usage> usage_of(JN& root) {
  auto out = std::make_shared<Usage>();
  std::set<const JN*> targets;
  preorder(root, [&](JN& node) {
    if (node.kind == JK::Assignment) {
      for (const auto& target : node.list) {
        JN* name = bare(target.get());
        if (name && name->kind == JK::Name) {
          targets.insert(name);
          if (name->binding) out->writes[name->binding].push_back(&node);
        }
      }
    } else if (node.kind == JK::LocalDeclaration) {
      if (!node.list.empty()) {
        for (const Binding* binding : node.bindings) {
          if (binding) out->writes[binding].push_back(&node);
        }
      }
    } else if (node.kind == JK::NumericFor) {
      if (node.binding) out->writes[node.binding].push_back(&node);
    } else if (node.kind == JK::GenericFor) {
      for (const Binding* binding : node.bindings) {
        if (binding) out->writes[binding].push_back(&node);
      }
    } else if (node.kind == JK::Name) {
      if (node.binding) out->reads[node.binding].push_back(&node);
    }
  });
  for (auto& entry : out->reads) {
    auto& list = entry.second;
    list.erase(std::remove_if(list.begin(), list.end(), [&](JN* read) { return targets.count(read) > 0; }), list.end());
  }
  return out;
}

// src/flow.js ao.ai/ao.u enclosing function: the innermost Function (or the root) that holds each
// target node (ao.bf).
std::map<JN*, JN*> enclosing_functions(JN& root, const std::set<JN*>& targets) {
  std::map<JN*, JN*> out;
  std::function<void(JN&, JN*)> visit = [&](JN& node, JN* current) {
    if (targets.count(&node)) out[&node] = current;
    JN* inside = node.kind == JK::Function ? &node : current;
    for_each_child(node, [&](NP& child) {
      if (child) visit(*child, inside);
    });
  };
  visit(root, &root);
  return out;
}

// ---------------------------------------------------------------- counter tests (src/flow.js q, r, s)

// A boolean flag in a loop test: an expression, or a literal true/false.
struct Flag {
  JN* node = nullptr;
  int constant = -1;  // -1 = node, 0 = false, 1 = true
};

bool same_flag(const Flag& a, const Flag& b) {
  if (a.constant >= 0 || b.constant >= 0) return a.constant == b.constant;
  return same_expr(a.node, b.node);
}

struct Test {  // src/flow.js q: `counter >= limit and flag`, or `counter <= limit and flag`
  bool descending;
  Flag flag;
  JN* counter;
  JN* limit;
};

struct Range {  // src/flow.js r: `test or test` over one counter and limit
  JN* counter;
  JN* limit;
  Flag flag;
};

std::optional<Test> single_test(JN* a, JN* counter) {
  JN* e = bare(a);
  if (!e || e->kind != JK::Binary || e->str != u"and") return std::nullopt;
  JN* f[2] = {bare(e->a.get()), bare(e->b.get())};
  JN* g = nullptr;
  for (JN* candidate : f) {
    if (candidate && candidate->kind == JK::Binary && (candidate->str == u">=" || candidate->str == u"<=")) {
      g = candidate;
      break;
    }
  }
  if (!g) return std::nullopt;
  JN* h = f[0] != g ? f[0] : f[1];  // src/flow.js: the first element that is not g
  if (!h) return std::nullopt;
  bool negated = false;
  JN* j = h;
  if (j->kind == JK::Unary && j->str == u"not") {
    negated = true;
    j = bare(j->a.get());
  }
  if (!j) return std::nullopt;
  S op = g->str;
  JN* m = g->a.get();
  JN* o = g->b.get();
  if (counter && !same_expr(m, counter)) {
    if (!same_expr(o, counter)) return std::nullopt;
    std::swap(m, o);
    op = op == u">=" ? u"<=" : u">=";
  }
  const bool descending = op == u">=";
  if (j->kind == JK::True || j->kind == JK::False) {
    const bool a2 = j->kind == JK::True ? !negated : negated;
    Flag flag;
    flag.constant = (descending ? a2 : !a2) ? 1 : 0;
    return Test{descending, flag, m, o};
  }
  if (j->kind != JK::Name || descending == negated) return std::nullopt;
  Flag flag;
  flag.node = j;
  return Test{descending, flag, m, o};
}

std::optional<Range> counter_range(JN* a, JN* counter) {
  JN* c = bare(a);
  if (!c || c->kind != JK::Binary || c->str != u"or") return std::nullopt;
  auto e = single_test(c->a.get(), counter);
  auto f = single_test(c->b.get(), counter);
  if (!e || !f || e->descending == f->descending || !same_flag(e->flag, f->flag) || !same_expr(e->counter, f->counter) ||
      !same_expr(e->limit, f->limit)) {
    return std::nullopt;
  }
  return Range{e->counter, e->limit, e->flag};
}

// src/flow.js s: `if not (range) then break end`.
std::optional<Range> break_test(JN* statement, JN* counter) {
  if (!statement || statement->kind != JK::If || !statement->elifs.empty() || statement->els) return std::nullopt;
  JN* body = statement->b.get();
  if (!body || body->list.size() != 1 || body->list[0]->kind != JK::Break) return std::nullopt;
  JN* e = bare(statement->a.get());
  if (!e || e->kind != JK::Unary || e->str != u"not") return std::nullopt;
  return counter_range(e->a.get(), counter);
}

// src/flow.js p: `counter = counter + step`.
struct Step {
  JN* counter;
  JN* step;
};

std::optional<Step> counter_step(JN* statement) {
  if (!statement || statement->kind != JK::Assignment) return std::nullopt;
  if (statement->list.size() != 1 || statement->list2.size() != 1) return std::nullopt;
  JN* counter = name_of(statement->list[0].get());
  JN* sum = bare(statement->list2[0].get());
  if (!counter || !sum || sum->kind != JK::Binary || sum->str != u"+" || !same_expr(sum->a.get(), counter)) {
    return std::nullopt;
  }
  return Step{counter, sum->b.get()};
}

// src/flow.js ao.g (inside v): the start of a counter from its earlier value `value - step`, or a
// literal sum.
struct Start {
  JN* node = nullptr;
  std::optional<double> number;
};

std::optional<Start> start_of(JN* expression, JN* step) {
  JN* e = bare(expression);
  if (!e) return std::nullopt;
  if (e->kind == JK::Binary && e->str == u"-" && same_expr(e->b.get(), step)) {
    return Start{e->a.get(), std::nullopt};
  }
  JN* increment = bare(step);
  if (e->kind == JK::Number && increment && increment->kind == JK::Number) {
    return Start{nullptr, e->num + increment->num};
  }
  return std::nullopt;
}

// src/flow.js ao.v: the value a counter holds before the loop, searched backwards.
std::optional<Start> loop_start(Stmts& list, std::size_t loop, JN* counter, JN* step) {
  for (std::size_t c = loop; c-- > 0;) {
    JN* s = list[c].get();
    if (s->kind == JK::LocalDeclaration) {
      std::size_t f = s->bindings.size();
      for (std::size_t i = 0; i < s->bindings.size(); ++i) {
        if (s->bindings[i] == counter->binding) f = i;
      }
      if (f == s->bindings.size()) continue;
      if (s->list.size() != s->bindings.size()) return std::nullopt;
      return start_of(s->list[f].get(), step);
    }
    if (s->kind != JK::Assignment) {
      if (writes_of(*s).count(counter->binding)) return std::nullopt;
      continue;
    }
    bool hits = false;
    for (const auto& target : s->list) {
      if (same_expr(target.get(), counter)) hits = true;
    }
    if (hits) {
      if (s->list.size() != 1 || s->list2.size() != 1) return std::nullopt;
      return start_of(s->list2[0].get(), step);
    }
  }
  return std::nullopt;
}

// ---------------------------------------------------------------- while -> numeric for (src/flow.js w)

bool while_to_for(Stmts& list, std::size_t index, Graveyard& grave) {
  JN* loop = list[index].get();
  if (!loop || loop->kind != JK::While || !is_truthy_value(loop->a.get())) return false;
  JN* body = loop->b.get();
  if (!body || body->list.size() < 2) return false;
  auto step = counter_step(body->list[0].get());
  if (!step) return false;
  auto range = break_test(body->list[1].get(), step->counter);
  if (!range || !same_expr(range->counter, step->counter) || !step->counter->binding) return false;

  std::vector<JN*> rest;
  for (std::size_t k = 2; k < body->list.size(); ++k) rest.push_back(body->list[k].get());
  const NameSet written = writes_of_list(rest);
  for (JN* candidate : {step->counter, step->step, range->limit}) {
    JN* name = name_of(candidate);
    if (name && name->binding && written.count(name->binding)) return false;
  }
  if (range->flag.node && range->flag.node->binding && mentions_list(rest, range->flag.node->binding)) return false;
  if (range->flag.constant >= 0) {
    JN* increment = bare(step->step);
    if (increment && increment->kind == JK::Number && ((increment->num < 0) != (range->flag.constant == 1))) return false;
  }
  auto start = loop_start(list, index, step->counter, step->step);
  if (!start) return false;

  // src/flow.js: a later `x = counter` in the body is the loop variable.
  JN* variable = step->counter;
  std::optional<std::size_t> removed;
  for (std::size_t a = 0; a < rest.size(); ++a) {
    auto store = assign1(rest[a]);
    if (!store || !same_expr(store->value, step->counter)) continue;
    if (store->target->binding == step->counter->binding) break;
    std::vector<JN*> before(rest.begin(), rest.begin() + static_cast<std::ptrdiff_t>(a));
    std::vector<JN*> after(rest.begin() + static_cast<std::ptrdiff_t>(a) + 1, rest.end());
    if (mentions_list(before, step->counter->binding) || mentions_list(after, step->counter->binding) ||
        mentions_list(before, store->target->binding) || writes_of_list(before).count(store->target->binding)) {
      break;
    }
    variable = store->target;
    removed = a;
    break;
  }
  const S variable_name = variable->str;
  const Binding* counter_binding = step->counter->binding;
  const Binding* variable_binding = variable->binding;
  for (const Binding* checked : {counter_binding, variable_binding}) {
    for (std::size_t d = index + 1; d < list.size(); ++d) {
      if (mentions(*list[d], checked)) return false;
      if (writes_of(*list[d]).count(checked)) break;
    }
  }

  // Everything is checked: build the loop.
  NP start_expression = start->number ? make_number(*start->number) : clone(*start->node);
  NP limit = clone(*range->limit);
  NP increment = clone(*step->step);
  std::vector<NP> body_statements;
  for (std::size_t k = 2; k < body->list.size(); ++k) {
    if (removed && k - 2 == *removed) {
      retire(body->list[k], grave);
      continue;
    }
    body_statements.push_back(std::move(body->list[k]));
  }
  NP replacement = make(JK::NumericFor);
  replacement->str = variable_name;
  replacement->a = std::move(start_expression);
  replacement->b = std::move(limit);
  replacement->c = std::move(increment);
  replacement->d = make_block(std::move(body_statements));
  replace_statement(list, index, std::move(replacement), grave);
  return true;
}

// ---------------------------------------------------------------- if-assign default (src/flow.js aa)

// src/flow.js z: the statement that holds the value a store reads (a local or an assignment).
struct Holder {
  JN* holder;
  JN* value;
  bool declared;
};

std::optional<Holder> value_holder(JN* s, JN* target) {
  if (!s) return std::nullopt;
  if (s->kind == JK::LocalDeclaration) {
    if (s->list.size() != 1 || s->names.size() != 1 || s->bindings.empty() || s->bindings[0] != target->binding) {
      return std::nullopt;
    }
    return Holder{s, s->list[0].get(), true};
  }
  if (s->kind != JK::Assignment) return std::nullopt;
  if (s->list2.size() != 1 || s->list.size() != 1 || !same_expr(s->list[0].get(), target)) return std::nullopt;
  return Holder{s, s->list2[0].get(), false};
}

// src/flow.js ao.x: the last statement before `index` that writes the binding.
long last_writer(Stmts& list, std::size_t index, const Binding* binding) {
  for (std::size_t d = index; d-- > 0;) {
    if (writes_of(*list[d]).count(binding)) return static_cast<long>(d);
  }
  return -1;
}

bool if_assign(Stmts& list, std::size_t b, Graveyard& grave) {
  JN* f = list[b].get();
  if (!f || f->kind != JK::If || !f->elifs.empty() || f->els) return false;
  JN* body = f->b.get();
  if (!body || body->list.size() != 1) return false;
  JN* store = body->list[0].get();
  if (!store || store->kind != JK::Assignment || store->list.size() != 1 || store->list2.size() != 1) return false;
  JN* target = name_of(store->list[0].get());
  if (!target || !target->binding) return false;
  JN* j = bare(store->list2[0].get());
  if (!j || j->kind == JK::Vararg || mentions(*j, target->binding)) return false;
  JN* l = bare(f->a.get());
  S op = u"and";
  if (l && l->kind == JK::Unary && l->str == u"not") {
    l = bare(l->a.get());
    op = u"or";
  }
  JN* p = name_of(l);
  if (!p || !p->binding || p->binding == target->binding) return false;
  const long q = last_writer(list, b, target->binding);
  if (q < 0) return false;
  auto holder = value_holder(list[static_cast<std::size_t>(q)].get(), target);
  if (!holder || !same_expr(holder->value, p)) return false;
  for (std::size_t a = static_cast<std::size_t>(q) + 1; a < b; ++a) {
    if (writes_of(*list[a]).count(p->binding)) return false;
  }
  if (holder->declared && static_cast<std::size_t>(q) != b - 1) return false;

  // Everything is checked: build `x = p or j` (or `and`/`not` forms as the JS does).
  NP combined = make_binary(op, make_name(p->str), std::move(*bare_slot(store->list2[0])));
  if (holder->declared) {
    JN* declaration = list[static_cast<std::size_t>(q)].get();
    for (auto& value : declaration->list) retire(value, grave);
    declaration->list.clear();
    declaration->list.push_back(std::move(combined));
    replace_statement(list, b, make_empty_do(), grave);
  } else {
    std::vector<NP> targets;
    targets.push_back(make_name(target->str));
    std::vector<NP> values;
    values.push_back(std::move(combined));
    replace_statement(list, b, make_assignment(std::move(targets), std::move(values)), grave);
  }
  return true;
}

// ---------------------------------------------------------------- generic-for idioms (src/flow.js aj, ak, al, am, at)

// src/flow.js aj: `ctrl, second = iterator(state, ctrl)`.
struct GenericIterator {
  JN* ctrl;
  JN* second;
  JN* iterator;
  JN* state;
};

JN* iterator_operand(JN* node) {
  JN* name = name_of(node);
  if (name) return name->binding ? name : nullptr;
  JN* d = bare(node);
  return is_literal(d) ? d : nullptr;
}

std::optional<GenericIterator> generic_iterator(JN* s) {
  if (!s || s->kind != JK::Assignment) return std::nullopt;
  if (s->list.empty() || s->list.size() > 2 || s->list2.size() != 1) return std::nullopt;
  JN* call = s->list2[0].get();
  if (!call || call->kind != JK::Call || call->list.size() != 2) return std::nullopt;
  JN* ctrl = name_of(s->list[0].get());
  if (!ctrl || !ctrl->binding || !same_expr(call->list[1].get(), ctrl)) return std::nullopt;
  JN* second = nullptr;
  if (s->list.size() == 2) {
    second = name_of(s->list[1].get());
    if (!second || !second->binding) return std::nullopt;
  }
  JN* iterator = iterator_operand(call->a.get());
  JN* state = iterator_operand(call->list[0].get());
  if (!iterator || !state) return std::nullopt;
  return GenericIterator{ctrl, second, iterator, state};
}

// src/flow.js ak: `if not ctrl then break end` or `if ctrl == nil then break end`.
bool loop_exit_on(JN* s, JN* ctrl) {
  if (!s || s->kind != JK::If || !s->elifs.empty() || s->els) return false;
  JN* body = s->b.get();
  if (!body || body->list.size() != 1 || body->list[0]->kind != JK::Break) return false;
  JN* e = bare(s->a.get());
  if (!e) return false;
  if (e->kind == JK::Unary && e->str == u"not") return same_expr(e->a.get(), ctrl);
  if (e->kind == JK::Binary && e->str == u"==") {
    JN* rhs = bare(e->b.get());
    return rhs && rhs->kind == JK::Nil && same_expr(e->a.get(), ctrl);
  }
  return false;
}

// src/flow.js ao.al: `a, b, c = f(x)` just before a loop over exactly (a, b, c). Moves the call out
// of the assignment (which becomes an empty do) and returns it.
NP loop_call_from_assignment(Stmts& list, std::size_t loop_index, const std::vector<const Binding*>& bindings,
                             JN* loop, Usage& usage, Graveyard& grave) {
  if (bindings.size() != 3 || !bindings[0] || !bindings[1] || !bindings[2]) return nullptr;
  if (bindings[0] == bindings[1] || bindings[0] == bindings[2] || bindings[1] == bindings[2]) return nullptr;
  const long h = last_writer(list, loop_index, bindings[2]);
  if (h < 0) return nullptr;
  JN* assignment = list[static_cast<std::size_t>(h)].get();
  if (assignment->kind != JK::Assignment) return nullptr;
  if (assignment->list.size() != 3 || assignment->list2.size() != 1) return nullptr;
  JN* call = assignment->list2[0].get();
  if (!call || (call->kind != JK::Call && call->kind != JK::MethodCall)) return nullptr;
  for (std::size_t a = 0; a < 3; ++a) {
    JN* target = name_of(assignment->list[a].get());
    if (!target || !target->binding || target->binding != bindings[a]) return nullptr;
  }
  for (const Binding* binding : bindings) {
    const std::size_t reads = usage.read_count(binding);
    if (!reads || static_cast<int>(reads) != reads_in(*loop, binding)) return nullptr;
    const int writes = static_cast<int>(usage.write_count(binding));
    if (writes - writes_in(*loop, binding) != 1) return nullptr;
  }
  NP taken = std::move(assignment->list2[0]);
  replace_statement(list, static_cast<std::size_t>(h), make_empty_do(), grave);
  return taken;
}

// src/flow.js am: `while true do ctrl, v = next(state, ctrl) if exit then break end ... end`.
bool while_to_generic_for(Stmts& list, std::size_t b, Usage& usage, Graveyard& grave) {
  JN* loop = list[b].get();
  if (!loop || loop->kind != JK::While || !is_truthy_value(loop->a.get())) return false;
  JN* body = loop->b.get();
  if (!body || body->list.size() < 2) return false;
  auto iterator = generic_iterator(body->list[0].get());
  if (!iterator || !loop_exit_on(body->list[1].get(), iterator->ctrl)) return false;
  std::size_t k = 2;
  JN* ctrl_target = iterator->ctrl;
  if (body->list.size() > 2) {
    auto advance = assign1(body->list[2].get());
    if (advance && same_expr(advance->value, iterator->ctrl) && advance->target->binding != iterator->ctrl->binding) {
      ctrl_target = advance->target;
      k = 3;
    }
  }
  std::vector<JN*> rest;
  for (std::size_t c = k; c < body->list.size(); ++c) rest.push_back(body->list[c].get());
  const NameSet written = writes_of_list(rest);
  for (JN* operand : {iterator->iterator, iterator->state}) {
    const Binding* binding = binding_of(operand);
    if (binding && written.count(binding)) return false;
  }
  if (written.count(iterator->ctrl->binding) ||
      (ctrl_target != iterator->ctrl && mentions_list(rest, iterator->ctrl->binding)) ||
      (iterator->second && iterator->second->binding == iterator->ctrl->binding)) {
    return false;
  }
  std::vector<const Binding*> watched = {iterator->ctrl->binding, ctrl_target->binding};
  if (iterator->second) watched.push_back(iterator->second->binding);
  for (const Binding* binding : watched) {
    for (std::size_t c = b + 1; c < list.size(); ++c) {
      if (mentions(*list[c], binding)) return false;
      if (writes_of(*list[c]).count(binding)) break;
    }
  }
  std::vector<S> names = {ctrl_target->str};
  if (iterator->second) names.push_back(iterator->second->str);
  const std::vector<const Binding*> loop_bindings = {binding_of(iterator->iterator), binding_of(iterator->state),
                                                     iterator->ctrl->binding};
  NP call = loop_call_from_assignment(list, b, loop_bindings, loop, usage, grave);
  std::vector<NP> expressions;
  if (call) {
    expressions.push_back(std::move(call));
  } else {
    expressions.push_back(clone(*iterator->iterator));
    expressions.push_back(clone(*iterator->state));
    expressions.push_back(make_name(iterator->ctrl->str));
  }
  NP new_body = make_block();
  for (std::size_t c = k; c < body->list.size(); ++c) new_body->list.push_back(std::move(body->list[c]));
  NP replacement = make(JK::GenericFor);
  replacement->names = std::move(names);
  replacement->list = std::move(expressions);
  replacement->a = std::move(new_body);
  replace_statement(list, b, std::move(replacement), grave);
  return true;
}

// src/flow.js ao.as: the call of unpack on `m` in a statement (null when none or ambiguous).
JN* unpack_of_binding(JN& statement, const Binding* binding) {
  JN* found = nullptr;
  bool ambiguous = false;
  preorder(statement, [&](JN& node) {
    if (node.kind != JK::Call || !unpack_callee(node.a.get())) return;
    if (node.list.size() != 1) return;
    JN* name = name_of(node.list[0].get());
    if (!name || name->binding != binding) return;
    if (found) ambiguous = true;
    found = &node;
  });
  return ambiguous ? nullptr : found;
}

// src/flow.js ar: a statement that can be moved past: an empty do, or assignments of bound names
// to functions, literals or bound names.
bool movable_statement(const JN* s) {
  if (!s) return false;
  if (s->kind == JK::Do) return !s->a || s->a->list.empty();
  if (s->kind != JK::Assignment) return false;
  for (const auto& target : s->list) {
    const JN* name = bare(target.get());
    if (!name || name->kind != JK::Name || !name->binding) return false;
  }
  for (const auto& value : s->list2) {
    const JN* v = bare(value.get());
    if (!v) return false;
    if (!(v->kind == JK::Function || is_literal(v)) && !(v->kind == JK::Name && v->binding)) return false;
  }
  return true;
}

// src/flow.js ao.at (the `at` loop idiom): a generic for over three bound names declared by an
// assignment from one call.
bool generic_for_call(Stmts& list, std::size_t b, Usage& usage, Graveyard& grave) {
  JN* loop = list[b].get();
  if (!loop || loop->kind != JK::GenericFor || loop->list.size() != 3) return false;
  std::vector<const Binding*> bindings;
  for (const auto& expression : loop->list) {
    JN* name = name_of(expression.get());
    if (!name || !name->binding) return false;
    bindings.push_back(name->binding);
  }
  NP call = loop_call_from_assignment(list, b, bindings, loop, usage, grave);
  if (!call) return false;
  for (auto& expression : loop->list) retire(expression, grave);
  loop->list.clear();
  loop->list.push_back(std::move(call));
  return true;
}

// src/flow.js ao.av: the last statement before `index` that is not an empty do.
long previous_nonempty(Stmts& list, std::size_t index) {
  for (std::size_t c = index; c-- > 0;) {
    const JN* s = list[c].get();
    if (s->kind != JK::Do || (s->a && !s->a->list.empty())) return static_cast<long>(c);
  }
  return -1;
}

// src/flow.js ao.aw: move assignments that directly precede a loop into its header.
bool sink_into_loop(Stmts& list, std::size_t b, Usage& usage, Graveyard& grave) {
  JN* loop = list[b].get();
  if (!loop) return false;
  struct Accessor {
    NP* slot;
    bool last;
  };
  std::vector<Accessor> accessors;
  if (loop->kind == JK::NumericFor) {
    accessors = {{&loop->a, false}, {&loop->b, false}, {&loop->c, false}};
  } else if (loop->kind == JK::GenericFor) {
    for (std::size_t d = 0; d < loop->list.size(); ++d) {
      accessors.push_back(Accessor{&loop->list[d], d + 1 == loop->list.size()});
    }
  } else {
    return false;
  }
  bool changed = false;
  for (std::size_t round = 0; round < accessors.size(); ++round) {
    const long idx = previous_nonempty(list, b);
    if (idx < 0) break;
    auto store = assign1(list[static_cast<std::size_t>(idx)].get());
    if (!store) break;
    const Binding* binding = store->target->binding;
    if (usage.read_count(binding) != 1 || static_cast<std::size_t>(reads_in(*loop, binding)) != 1 ||
        usage.write_count(binding) != 1 || writes_in(*loop, binding) != 0) {
      break;
    }
    const Accessor* found = nullptr;
    for (const Accessor& accessor : accessors) {
      const JN* header = name_of(accessor.slot->get());
      if (header && header->binding == binding) {
        found = &accessor;
        break;
      }
    }
    if (!found || (found->last && is_multi(bare(store->value)))) break;
    NP& value_slot = list[static_cast<std::size_t>(idx)]->list2[0];
    *found->slot = std::move(value_slot);
    replace_statement(list, static_cast<std::size_t>(idx), make_empty_do(), grave);
    changed = true;
  }
  return changed;
}

// src/flow.js ao.ai: `t = {f()}` followed by `x = t[1]`, `y = t[2]`, ... becomes `x, y = f()`.
struct IndexStore {
  std::size_t at;
  long key;
  const Binding* binding;
};

bool table_to_tuple(JN& block, Stmts& list, std::size_t b, Usage& usage, Graveyard& grave) {
  auto store = assign1(list[b].get());
  if (!store) return false;
  JN* table = bare(store->value);
  if (!table || table->kind != JK::Table || table->list.size() != 1 || table->list[0]->ekey) return false;
  JN* call = table->list[0]->b.get();
  if (!call || (call->kind != JK::Call && call->kind != JK::MethodCall)) return false;
  const Binding* holder = store->target->binding;
  if (usage.write_count(holder) != 1) return false;
  std::vector<IndexStore> picks;
  for (std::size_t a = b + 1; a < list.size(); ++a) {
    auto indexed = assign1(list[a].get());
    if (!indexed) continue;
    JN* index = bare(indexed->value);
    if (!index || index->kind != JK::Index) continue;
    JN* base = name_of(index->a.get());
    if (!base || base->binding != holder) continue;
    JN* key = bare(index->b.get());
    if (!key || key->kind != JK::Number || key->num != static_cast<long>(key->num) || key->num < 1) return false;
    picks.push_back(IndexStore{a, static_cast<long>(key->num), indexed->target->binding});
  }
  if (picks.empty() || static_cast<std::size_t>(reads_in(block, holder)) != picks.size() ||
      usage.read_count(holder) != picks.size()) {
    return false;
  }
  std::set<long> keys;
  for (const IndexStore& pick : picks) keys.insert(pick.key);
  if (keys.size() != picks.size()) return false;
  for (std::size_t a = 1; a <= picks.size(); ++a) {
    if (!keys.count(static_cast<long>(a))) return false;
  }
  std::set<const Binding*> targets;
  for (const IndexStore& pick : picks) targets.insert(pick.binding);
  if (targets.size() != picks.size() || targets.count(holder)) return false;
  std::set<std::size_t> positions;
  for (const IndexStore& pick : picks) positions.insert(pick.at);
  for (std::size_t a = b + 1; a < picks.back().at; ++a) {
    if (positions.count(a)) continue;
    const NameSet written = writes_of(*list[a]);
    if (written.count(holder)) return false;
    for (const Binding* target : targets) {
      if (written.count(target) || mentions(*list[a], target)) return false;
    }
  }

  std::vector<IndexStore> ordered = picks;
  std::sort(ordered.begin(), ordered.end(), [](const IndexStore& x, const IndexStore& y) { return x.key < y.key; });
  NP taken_call = std::move(table->list[0]->b);
  std::vector<NP> targets_out;
  for (const IndexStore& pick : ordered) {
    NP* slot = bare_slot(list[pick.at]->list[0]);
    targets_out.push_back(std::move(*slot));
  }
  std::vector<NP> values_out;
  values_out.push_back(std::move(taken_call));
  replace_statement(list, b, make_assignment(std::move(targets_out), std::move(values_out)), grave);
  for (const IndexStore& pick : picks) replace_statement(list, pick.at, make_empty_do(), grave);
  return true;
}

// ---------------------------------------------------------------- unpack and select (src/flow.js ay, az, ba, bd)

// src/flow.js az: the single argument of `unpack(x)` (raw), or null.
JN* unpack_arg_of(JN* node) {
  if (!node || node->kind != JK::Call) return nullptr;
  return unpack_argument(*node);
}

// src/flow.js ba: `select(k, values)` with a positive integer k.
struct Select {
  std::size_t skip;
  JN* values;
};

std::optional<Select> select_call(JN& node) {
  if (node.kind != JK::Call || !global_name(node.a.get(), u"select")) return std::nullopt;
  if (node.list.size() != 2) return std::nullopt;
  JN* k = bare(node.list[0].get());
  if (!k || k->kind != JK::Number || k->num != static_cast<long>(k->num) || k->num < 1) return std::nullopt;
  return Select{static_cast<std::size_t>(k->num) - 1, node.list[1].get()};
}

// src/flow.js bd: `unpack({f()})` -> `f()`, `select(1, f())` -> `f()`, and `select(k, unpack({...}))`
// with a simple prefix -> the last item. Returns the slot to move out of the call.
NP* unpack_select_slot(JN& node) {
  if (JN* arg = unpack_arg_of(&node)) {
    auto items = table_items(arg);
    if (!items || items->size() != 1) return nullptr;
    std::vector<JN*> values;
    for (NP* slot : *items) values.push_back(slot->get());
    if (!simple_then_multi(values)) return nullptr;
    return (*items)[0];
  }
  auto select = select_call(node);
  if (!select) return nullptr;
  if (select->skip == 0) {
    if (!is_multi(select->values)) return nullptr;
    return &node.list[1];
  }
  JN* inner = unpack_arg_of(select->values);
  auto items = table_items(inner);
  if (!items) return nullptr;
  std::vector<JN*> values;
  for (NP* slot : *items) values.push_back(slot->get());
  if (!simple_then_multi(values) || values.size() != select->skip + 1) return nullptr;
  return (*items).back();
}

// src/flow.js ab: `s.f(s, ...)` -> `s:f(...)` for a plain identifier method.
NP method_call_from(NP& slot) {
  JN& node = *slot;
  if (node.kind != JK::Call || node.list.empty()) return nullptr;
  NP* callee_slot = bare_slot(node.a);
  JN* callee = callee_slot ? callee_slot->get() : nullptr;
  if (!callee || callee->kind != JK::Index) return nullptr;
  JN* key = bare(callee->b.get());
  if (!key || key->kind != JK::String || !plain_identifier_public(key->str)) return nullptr;
  if (!same_expr(callee->a.get(), node.list[0].get())) return nullptr;
  NP base = std::move(callee->a);
  std::vector<NP> args;
  for (std::size_t k = 1; k < node.list.size(); ++k) args.push_back(std::move(node.list[k]));
  return make_method(std::move(base), key->str, std::move(args));
}

// ---------------------------------------------------------------- varargs (src/flow.js bf, bg)

bool vararg_table_entry(JN* table_expr) {
  auto items = table_items(table_expr);
  if (!items || items->size() != 1) return false;
  JN* value = bare((*items)[0]->get());
  return value && value->kind == JK::Vararg;
}

// src/flow.js bg: `t = {...}` with the only write, and every `unpack(t)` in the same function,
// becomes `unpack({...})` at each use, which the unpack rule then simplifies.
bool vararg_forward(JN& root, Stmts& list, std::size_t index, Usage& usage, Graveyard& grave) {
  auto store = assign1(list[index].get());
  if (!store) return false;
  const Binding* holder = store->target->binding;
  if (!holder) return false;
  JN* table = bare(store->value);
  if (!vararg_table_entry(table)) return false;
  const auto writes = usage.writes.find(holder);
  if (writes == usage.writes.end() || writes->second.size() != 1 || writes->second[0] != list[index].get()) return false;
  const auto reads = usage.reads.find(holder);
  if (reads == usage.reads.end() || reads->second.empty()) return false;

  std::vector<JN*> uses;
  preorder(root, [&](JN& node) {
    JN* arg = unpack_arg_of(&node);
    JN* name = bare(arg);
    if (name && name->kind == JK::Name && name->binding == holder) uses.push_back(&node);
  });
  if (uses.size() != reads->second.size()) return false;
  std::set<JN*> use_set(uses.begin(), uses.end());
  std::set<JN*> anchored = use_set;
  anchored.insert(list[index].get());
  const auto functions = enclosing_functions(root, anchored);
  const auto own = functions.find(list[index].get());
  if (own == functions.end()) return false;
  for (JN* use : uses) {
    const auto found = functions.find(use);
    if (found == functions.end() || found->second != own->second) return false;
  }

  // Replace each unpack(t) with unpack(<clone of the table>), keeping the callee.
  JN* value_table = table;
  std::function<void(NP&)> replace_uses = [&](NP& slot) {
    if (!slot || !use_set.count(slot.get())) return;
    NP base = std::move(slot->a);
    std::vector<NP> args;
    args.push_back(clone(*value_table));
    NP old = std::move(slot);
    grave.push_back(std::move(old));
    slot = make_call(std::move(base), std::move(args));
  };
  transform_children(root, replace_uses);
  replace_statement(list, index, make_empty_do(), grave);
  return true;
}

// src/flow.js ao.an: `t = {f()}` with one use `unpack(t)` in a later statement, the call moves to
// that use.
bool unpack_local(Stmts& list, std::size_t b, Usage& usage, Graveyard& grave) {
  auto store = assign1(list[b].get());
  if (!store) return false;
  JN* table = bare(store->value);
  if (!table || table->kind != JK::Table || table->list.size() != 1 || table->list[0]->ekey) return false;
  JN* call = table->list[0]->b.get();
  if (!call || (call->kind != JK::Call && call->kind != JK::MethodCall)) return false;
  const Binding* holder = store->target->binding;
  if (usage.write_count(holder) != 1 || usage.read_count(holder) != 1) return false;
  std::size_t at = list.size();
  JN* found = nullptr;
  for (std::size_t a = b + 1; a < list.size(); ++a) {
    JN* hit = unpack_of_binding(*list[a], holder);
    if (hit) {
      at = a;
      found = hit;
      break;
    }
  }
  if (!found || at == list.size() || reads_in(*list[at], holder) != 1) return false;
  const NameSet names = names_in(*call);
  for (std::size_t a = b + 1; a < at; ++a) {
    if (!movable_statement(list[a].get())) return false;
    for (const Binding* written : writes_of(*list[a])) {
      if (names.count(written)) return false;
    }
  }
  bool done = false;
  std::function<void(NP&)> replace = [&](NP& slot) {
    if (done || slot.get() != found) return;
    done = true;
    NP old = std::move(slot);
    grave.push_back(std::move(old));
    slot = std::move(table->list[0]->b);
  };
  transform(list[at], replace);
  if (!done) return false;
  replace_statement(list, b, make_empty_do(), grave);
  return true;
}

}  // namespace

// src/flow.js bh: the driver. Walks the chunk once for the local rewrites, then runs the table,
// loop and vararg rules over fresh usage maps when a previous change invalidated them, and finally
// the call rules (unpack/select and the method form).
std::size_t run_idioms(JN& chunk) {
  std::size_t changes = 0;
  bool has_results = false;
  bool has_varargs = false;
  bool has_loops = false;
  std::shared_ptr<Usage> usage;
  long version = -1;
  Graveyard grave;
  auto get_usage = [&]() {
    if (version != static_cast<long>(changes)) {
      usage = usage_of(chunk);
      version = static_cast<long>(changes);
    }
    return usage;
  };

  preorder(chunk, [&](JN& node) {
    if (node.kind == JK::Block) {
      for (std::size_t i = 0; i < node.list.size(); ++i) {
        if (if_assign(node.list, i, grave)) changes += 1;
      }
      for (std::size_t i = 0; i < node.list.size(); ++i) {
        if (while_to_for(node.list, i, grave)) changes += 1;
      }
    } else if (node.kind == JK::While || node.kind == JK::GenericFor || node.kind == JK::NumericFor) {
      has_loops = true;
    } else if (node.kind == JK::Assignment && node.list2.size() == 1) {
      JN* value = bare(node.list2[0].get());
      if (!value || value->kind != JK::Table || value->list.size() != 1) return;
      JN* item = value->list[0] ? bare(value->list[0]->b.get()) : nullptr;
      if (item && (item->kind == JK::Call || item->kind == JK::MethodCall)) has_results = true;
      if (item && item->kind == JK::Vararg) has_varargs = true;
    }
  });

  if (has_results) {
    auto uses = get_usage();
    preorder(chunk, [&](JN& node) {
      if (node.kind != JK::Block) return;
      for (std::size_t i = 0; i < node.list.size(); ++i) {
        if (unpack_local(node.list, i, *uses, grave)) changes += 1;
      }
      for (std::size_t i = 0; i < node.list.size(); ++i) {
        if (table_to_tuple(node, node.list, i, *uses, grave)) changes += 1;
      }
    });
  }

  if (has_loops) {
    auto uses = get_usage();
    preorder(chunk, [&](JN& node) {
      if (node.kind != JK::Block) return;
      for (std::size_t i = 0; i < node.list.size(); ++i) {
        if (while_to_generic_for(node.list, i, *uses, grave)) changes += 1;
      }
      for (std::size_t i = 0; i < node.list.size(); ++i) {
        if (sink_into_loop(node.list, i, *uses, grave)) changes += 1;
      }
      for (std::size_t i = 0; i < node.list.size(); ++i) {
        if (generic_for_call(node.list, i, *uses, grave)) changes += 1;
      }
    });
  }

  if (has_varargs) {
    auto uses = get_usage();
    std::vector<std::pair<JN*, std::size_t>> candidates;
    preorder(chunk, [&](JN& node) {
      if (node.kind != JK::Block) return;
      for (std::size_t i = 0; i < node.list.size(); ++i) {
        if (node.list[i]->kind == JK::Assignment) candidates.emplace_back(&node, i);
      }
    });
    for (const auto& candidate : candidates) {
      if (vararg_forward(chunk, candidate.first->list, candidate.second, *uses, grave)) changes += 1;
    }
  }

  std::function<void(NP&)> calls = [&](NP& slot) {
    if (!slot || slot->kind != JK::Call) return;
    if (NP* result_slot = unpack_select_slot(*slot)) {
      NP result = std::move(*result_slot);
      NP old = std::move(slot);
      grave.push_back(std::move(old));
      slot = std::move(result);
      changes += 1;
      return;
    }
    NP result = method_call_from(slot);
    if (result) {
      NP old = std::move(slot);
      grave.push_back(std::move(old));
      slot = std::move(result);
      changes += 1;
    }
  };
  transform_children(chunk, calls);
  return changes;
}

}  // namespace js
}  // namespace prometheus
