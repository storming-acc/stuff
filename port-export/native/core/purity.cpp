#include "purity.hpp"

#include "positions.hpp"
#include "predicates.hpp"
#include "scope.hpp"

#include <functional>
#include <utility>

namespace prometheus {
namespace js {
namespace {

// src/flow.js ak: depth limit of every recursive predicate.
constexpr int kLimit = 96;

using Set = std::set<const Binding*>;

// src/flow.js ak.n: names of pure builtins (callable with no effect).
const std::set<S>& builtins() {
  static const std::set<S> names = {u"pcall", u"xpcall", u"select", u"type", u"tostring", u"tonumber", u"unpack",
                                    u"rawequal", u"rawget", u"rawset", u"rawlen", u"setmetatable", u"getmetatable",
                                    u"newproxy", u"next", u"ipairs", u"pairs", u"loadstring", u"load", u"gcinfo",
                                    u"collectgarbage", u"getfenv"};
  return names;
}
// src/flow.js ak.o: library tables (their fields are pure unless listed as impure calls).
const std::set<S>& libraries() {
  static const std::set<S> names = {u"math", u"string", u"table", u"debug", u"os", u"coroutine",
                                    u"bit", u"bit32", u"utf8", u"jit"};
  return names;
}
// src/flow.js ak.r: library fields that have effects.
const std::set<S>& impure_fields() {
  static const std::set<S> names = {u"coroutine.yield", u"coroutine.resume", u"coroutine.wrap", u"coroutine.close",
                                    u"os.exit", u"os.remove", u"os.rename", u"os.execute", u"os.setlocale",
                                    u"os.tmpname", u"debug.setupvalue", u"debug.setlocal", u"debug.upvaluejoin",
                                    u"debug.setmetatable", u"debug.setfenv", u"debug.debug"};
  return names;
}
// src/flow.js ak.t: global names that have effects.
const std::set<S>& impure_names() {
  static const std::set<S> names = {u"error", u"assert", u"print", u"pcall_", u"os_exit"};
  return names;
}
// src/flow.js ak.ag (LOADERS): calls that can load code, so a function calling them is not sealed.
const std::set<S>& loaders() {
  static const std::set<S> names = {u"load", u"loadstring", u"loadfile", u"dofile", u"require"};
  return names;
}

// src/flow.js ak.D (module j): a Name with no binding, or with the global binding.
bool global_reference(const JN* node) {
  return node && node->kind == JK::Name && (!node->binding || node->binding->kind == Binding::Kind::Global);
}

// src/flow.js ak.s: `base.index` where base is a Name and index a string, naming an impure field.
bool impure_field(const JN* base, const JN* index) {
  if (!index || index->kind != JK::String) return false;
  return impure_fields().count(base->str + u"." + index->str) > 0;
}

// src/flow.js traversal walk: pre-order; a visitor returning false skips the node's children.
void walk(JN& node, const std::function<bool(JN&)>& enter) {
  if (!enter(node)) return;
  for_each_child(node, [&](NP& child) {
    if (child) walk(*child, enter);
  });
}

// src/flow.js ak.Ks (collect): the Name nodes under `root`, root included.
std::vector<JN*> names_under(JN& root) {
  std::vector<JN*> out;
  walk(root, [&](JN& node) {
    if (node.kind == JK::Name) out.push_back(&node);
    return true;
  });
  return out;
}

// ScopeFrame of a statement block: `allowed` is the JS truthiness of the returns-allowed argument (a
// Set or true), `locals` the declared-locals Set when it is a Set (null for a boolean).
struct ScopeFrame {
  bool allowed = false;
  std::optional<Set> locals;
};

bool value_pure(JN* a, Facts& b, Set& d, int e);
bool callee_safe(JN* a, Facts& b, Set& d, int e);
bool callee_table(JN* a, Facts& b, Set& d, int e);
bool expression_ok(JN* a, Facts& b, Set& d, int e);
bool stable_value(JN* a, Facts& b, int e);
bool stable_table(JN* a, Facts& b, int e);
bool calls_with_reads(JN& a, Facts& b);
bool target_safe(JN* a, Facts& b, const ScopeFrame& frame, int f);
bool block_pure(JN* block, Facts& b, Set& seen, int depth, const ScopeFrame& frame);
bool statement_pure(JN* a, Facts& b, Set& seen, int e, const ScopeFrame& frame);
bool value_chain(const Binding* a, Facts& b, const std::function<bool(const Binding*)>& test, Set& seen, int g);

// src/flow.js ak.v (module-level function): a value with no effect.
bool value_pure(JN* a, Facts& b, Set& d, int e) {
  if (!a || e > kLimit) return false;
  switch (a->kind) {
    case JK::Nil: case JK::True: case JK::False: case JK::Number: case JK::String:
      return true;
    case JK::Function: {
      if (b.cells) {
        const auto known = b.loose.find(a);
        if (known != b.loose.end()) {
          for (const Binding* cell : known->second.cells) b.cells->insert(cell);
          return known->second.ok;
        }
        Set* outer = b.cells;
        Facts::Loose& entry = b.loose[a];
        entry = Facts::Loose{};
        b.cells = &entry.cells;
        ScopeFrame params{true, Set{}};
        for (const Binding* binding : a->bindings) {
          if (binding) params.locals->insert(binding);
        }
        Set seen;
        const bool ok = block_pure(a->a.get(), b, seen, e + 1, params);
        b.cells = outer;
        Facts::Loose& done = b.loose[a];
        done.ok = ok;
        for (const Binding* cell : done.cells) outer->insert(cell);
        return ok;
      }
      const auto memo = b.functions.find(a);
      if (memo != b.functions.end()) return memo->second;
      b.functions[a] = false;
      ScopeFrame params{true, Set{}};
      for (const Binding* binding : a->bindings) {
        if (binding) params.locals->insert(binding);
      }
      Set seen;
      const bool ok = block_pure(a->a.get(), b, seen, e + 1, params);
      b.functions[a] = ok;
      return ok;
    }
    case JK::Vararg:
      return false;
    case JK::Name: {
      if (impure_names().count(a->str)) return false;
      if (global_reference(a)) return builtins().count(a->str) > 0 || libraries().count(a->str) > 0;
      const Binding* c = a->binding;
      if (!c || !is_local(c)) return false;
      if (d.count(c)) return true;
      d.insert(c);
      const auto* values = b.values_or_derived(c);
      if (!values) return false;
      for (JN* value : *values) {
        Set copy = d;
        if (!value_pure(value, b, copy, e + 1)) return false;
      }
      const auto* filled = b.filled_of(c);
      if (!filled) return true;
      for (JN* value : *filled) {
        Set copy = d;
        if (!value || !value_pure(value, b, copy, e + 1)) return false;
      }
      return true;
    }
    case JK::Paren:
      return value_pure(a->a.get(), b, d, e + 1);
    case JK::Unary:
      return value_pure(a->a.get(), b, d, e + 1);
    case JK::Binary: {
      if (!value_pure(a->a.get(), b, d, e + 1)) return false;
      Set copy = d;
      return value_pure(a->b.get(), b, copy, e + 1);
    }
    case JK::Index: {
      if (global_reference(a->a.get()) && impure_field(a->a.get(), a->b.get())) return false;
      if (!value_pure(a->a.get(), b, d, e + 1)) return false;
      Set copy = d;
      return value_pure(a->b.get(), b, copy, e + 1);
    }
    case JK::Table:
      for (const auto& entry : a->list) {
        if (entry->ekey && entry->a) {
          Set copy = d;
          if (!value_pure(entry->a.get(), b, copy, e + 1)) return false;
        }
        Set copy = d;
        if (!value_pure(entry->b.get(), b, copy, e + 1)) return false;
      }
      return true;
    case JK::Call:
    case JK::MethodCall: {
      bool base_ok;
      if (a->kind == JK::Call) {
        Set fresh;
        base_ok = callee_safe(a->a.get(), b, fresh, e + 1);
      } else {
        Set copy = d;
        base_ok = value_pure(a->a.get(), b, copy, e + 1);
      }
      if (!base_ok) return false;
      for (const auto& arg : a->list) {
        Set copy = d;
        if (!value_pure(arg.get(), b, copy, e + 1)) return false;
      }
      return true;
    }
    default:
      return false;
  }
}

// src/flow.js ak.y: a callee that is a known table (a library table or a pure builtin).
bool callee_table(JN* a, Facts& b, Set& d, int e) {
  if (!a || e > kLimit) return false;
  switch (a->kind) {
    case JK::Nil: case JK::True: case JK::False: case JK::Number: case JK::String: case JK::Table:
      return true;
    case JK::Name: {
      if (global_reference(a)) return libraries().count(a->str) > 0;
      const Binding* c = a->binding;
      if (!c || d.count(c)) return false;
      d.insert(c);
      const auto* callees = b.callees_of(c);
      if (!callees || callees->empty()) return false;
      for (JN* callee : *callees) {
        Set copy = d;
        if (!callee_table(callee, b, copy, e + 1)) return false;
      }
      return true;
    }
    case JK::Paren:
      return callee_table(a->a.get(), b, d, e + 1);
    default:
      return false;
  }
}

// src/flow.js ak.z: a callee that is safe to call (pure builtin, or local whose callees are all safe).
bool callee_safe(JN* a, Facts& b, Set& d, int e) {
  if (!a || e > kLimit) return false;
  if (a->kind == JK::Paren) return callee_safe(a->a.get(), b, d, e + 1);
  if (a->kind == JK::Name) {
    if (impure_names().count(a->str)) return false;
    if (global_reference(a)) return builtins().count(a->str) > 0;
    const Binding* c = a->binding;
    if (!c) return builtins().count(a->str) > 0;
    if (d.count(c)) return false;
    d.insert(c);
    std::vector<JN*> values;
    if (const auto* callees = b.callees_of(c)) {
      for (JN* callee : *callees) {
        Set fresh;
        if (!callee_table(callee, b, fresh, e + 1)) values.push_back(callee);
      }
    }
    if (values.empty()) return false;
    for (JN* value : values) {
      Set copy = d;
      if (!callee_safe(value, b, copy, e + 1)) return false;
    }
    return true;
  }
  if (a->kind == JK::Index) {
    JN* base = a->a.get();
    JN* index = a->b.get();
    if (global_reference(base)) {
      if (!libraries().count(base->str) || impure_field(base, index)) return false;
      return !index || index->kind == JK::String;
    }
    Set fresh;
    if (!value_pure(base, b, fresh, e + 1)) return false;
    Set fresh2;
    return !index || value_pure(index, b, fresh2, e + 1);
  }
  if (a->kind == JK::Function) {
    Set fresh;
    return value_pure(a, b, fresh, e + 1);
  }
  if (a->kind == JK::Binary && (a->str == u"or" || a->str == u"and")) {
    std::vector<JN*> parts;
    for (JN* part : {a->a.get(), a->b.get()}) {
      Set fresh;
      if (!callee_table(part, b, fresh, e + 1)) parts.push_back(part);
    }
    if (parts.empty()) return false;
    for (JN* part : parts) {
      if (!callee_safe(part, b, d, e + 1)) return false;
    }
    return true;
  }
  Set fresh;
  return value_pure(a, b, fresh, e + 1);
}

// src/flow.js ak.ah (sealed): every Name inside `function` is declared inside it, except the
// callee bases of sealed calls (which must not load code).
bool sealed(JN& function, Facts& b) {
  std::set<const JN*> declared_nodes;
  std::set<const JN*> exempt;
  walk(function, [&](JN& node) {
    declared_nodes.insert(&node);
    if (node.kind != JK::Call) return true;
    Set fresh;
    if (!callee_safe(node.a.get(), b, fresh, 0)) return true;
    const auto names = names_under(*node.a);
    for (JN* name : names) {
      if (loaders().count(name->str)) return true;
    }
    for (JN* name : names) exempt.insert(name);
    return true;
  });
  bool ok = true;
  walk(function, [&](JN& node) {
    if (node.kind != JK::Name || exempt.count(&node)) return true;
    const Binding* binding = node.binding;
    if (!binding || !is_local(binding) || !binding->declaration || !declared_nodes.count(binding->declaration)) {
      ok = false;
    }
    return true;
  });
  return ok;
}

// src/flow.js ak.ai: a stable value (literal, sealed function, or table of stable values).
bool stable_value(JN* a, Facts& b, int e) {
  JN* f = bare(a);
  if (!f || e > kLimit) return false;
  switch (f->kind) {
    case JK::Nil: case JK::True: case JK::False: case JK::Number: case JK::String:
      return true;
    case JK::Function:
      return sealed(*f, b);
    case JK::Table:
      for (const auto& entry : f->list) {
        if (!stable_value(entry->b.get(), b, e + 1)) return false;
        if (entry->ekey && !stable_value(entry->a.get(), b, e + 1)) return false;
      }
      return true;
    default:
      return false;
  }
}

// src/flow.js ak.Es: a call whose arguments are all stable values.
bool call_stable_impl(JN* a, Facts& b) {
  if (!a || a->kind != JK::Call) return false;
  for (const auto& arg : a->list) {
    if (!stable_value(arg.get(), b, 0)) return false;
  }
  return true;
}

// src/flow.js ak.ak: a stable table, or setmetatable(stable table, table without __newindex).
bool stable_table(JN* a, Facts& b, int e) {
  JN* f = bare(a);
  if (!f || e > kLimit) return false;
  if (f->kind == JK::Table || stable_value(f, b, e)) return true;
  if (f->kind != JK::Call) return false;
  JN* g = bare(f->a.get());
  if (!g || g->kind != JK::Name || !global_reference(g) || g->str != u"setmetatable") return false;
  if (f->list.size() != 2 || !stable_table(f->list[0].get(), b, e + 1)) return false;
  JN* j = bare(f->list[1].get());
  if (!j || j->kind != JK::Table) return false;
  for (const auto& entry : j->list) {
    if (!entry->ekey || !entry->a || entry->a->kind != JK::String || entry->a->str == u"__newindex") return false;
  }
  return true;
}

// src/flow.js ak.al: every value of a local, followed through alias chains, passes `test`.
bool value_chain(const Binding* a, Facts& b, const std::function<bool(const Binding*)>& test, Set& seen, int g) {
  if (!a || !is_local(a) || seen.count(a) || g > kLimit) return false;
  seen.insert(a);
  if (!test(a)) return false;
  const auto* values = b.values_of(a);
  if (!values || values->empty()) return false;
  for (JN* value : *values) {
    JN* unwrapped = bare(value);
    if (unwrapped && unwrapped->kind == JK::Name && unwrapped->binding) {
      if (!value_chain(unwrapped->binding, b, test, seen, g + 1)) return false;
    } else if (!stable_table(value, b, g + 1)) {
      return false;
    }
  }
  return true;
}

// src/flow.js ak.am: a write target that cannot change a value another part of the code reads.
bool target_safe(JN* a, Facts& b, const ScopeFrame& frame, int f) {
  if (!a || f > kLimit) return false;
  auto in_locals = [&](const Binding* binding) {
    return frame.locals && frame.locals->count(binding) > 0;
  };
  auto touchable = [&](const Binding* binding) {
    if (!binding->captured || in_locals(binding)) return true;
    if (b.cells) {
      b.cells->insert(binding);
      return true;
    }
    return false;
  };
  if (a->kind == JK::Name) {
    const Binding* binding = a->binding;
    if (!binding || !is_local(binding)) return false;
    return touchable(binding);
  }
  if (a->kind == JK::Index) {
    JN* base = bare(a->a.get());
    if (!base || base->kind != JK::Name) return false;
    Set seen;
    return value_chain(base->binding, b, touchable, seen, f + 1);
  }
  return false;
}

// src/flow.js ak.ac (module-level): an expression whose evaluation writes nothing.
bool expression_ok(JN* a, Facts& b, Set& d, int e) {
  if (!a) return true;
  if (e > kLimit) return false;
  switch (a->kind) {
    case JK::Nil: case JK::True: case JK::False: case JK::Number: case JK::String: case JK::Vararg:
    case JK::Name: case JK::Function:
      return true;
    case JK::Paren: case JK::Unary:
      return expression_ok(a->a.get(), b, d, e + 1);
    case JK::Binary:
      return expression_ok(a->a.get(), b, d, e + 1) && expression_ok(a->b.get(), b, d, e + 1);
    case JK::Index:
      return expression_ok(a->a.get(), b, d, e + 1) && expression_ok(a->b.get(), b, d, e + 1);
    case JK::Table:
      for (const auto& entry : a->list) {
        if (entry->ekey && entry->a && !expression_ok(entry->a.get(), b, d, e + 1)) return false;
        if (!expression_ok(entry->b.get(), b, d, e + 1)) return false;
      }
      return true;
    case JK::Call: {
      Set copy = d;
      if (!callee_safe(a->a.get(), b, copy, e + 1)) return false;
      for (const auto& arg : a->list) {
        if (!expression_ok(arg.get(), b, d, e + 1)) return false;
      }
      return true;
    }
    case JK::MethodCall: {
      Set fresh;
      if (!value_pure(a->a.get(), b, fresh, e + 1)) return false;
      for (const auto& arg : a->list) {
        Set arg_fresh;
        if (!value_pure(arg.get(), b, arg_fresh, e + 1)) return false;
      }
      return true;
    }
    default:
      return false;
  }
}

// src/flow.js ak.ad (As): the locals an expression reads through alias chains, in order.
void collect_chain(JN* a, Facts& b, std::vector<const Binding*>& chain) {
  if (!a || a->kind == JK::Function) return;
  if (a->kind == JK::Name) {
    const Binding* e = a->binding;
    while (e && is_local(e)) {
      for (const Binding* seen : chain) {
        if (seen == e) return;
      }
      chain.push_back(e);
      const auto* values = b.values_of(e);
      JN* f = (values && values->size() == 1) ? (*values)[0] : nullptr;
      while (f && f->kind == JK::Paren) f = f->a.get();
      e = (f && f->kind == JK::Name) ? f->binding : nullptr;
    }
    return;
  }
  for_each_child(*a, [&](NP& child) { collect_chain(child.get(), b, chain); });
}

// src/flow.js ak.ae: a call under `a` whose base or arguments (outside functions) read a local.
bool calls_with_reads(JN& a, Facts& b) {
  bool found = false;
  walk(a, [&](JN& node) {
    if (found || node.kind == JK::Function) return false;
    if (node.kind != JK::Call && node.kind != JK::MethodCall) return true;
    std::vector<const Binding*> chain;
    if (node.kind == JK::MethodCall || (node.a && node.a->kind != JK::Name)) collect_chain(node.a.get(), b, chain);
    for (const auto& arg : node.list) collect_chain(arg.get(), b, chain);
    for (const Binding* binding : chain) {
      if (!binding->reads.empty()) found = true;
    }
    return true;
  });
  return found;
}

// src/flow.js ak.an: the bindings a statement declares.
void declared_by(JN& statement, std::set<const Binding*>& out) {
  switch (statement.kind) {
    case JK::LocalDeclaration: case JK::GenericFor:
      for (const Binding* binding : statement.bindings) out.insert(binding);
      break;
    case JK::LocalFunction: case JK::NumericFor:
      out.insert(statement.binding);
      break;
    default:
      break;
  }
}

// src/flow.js ak.ao: a block of statements that all have no effect.
bool block_pure(JN* block, Facts& b, Set& seen, int depth, const ScopeFrame& frame) {
  if (!block || depth > kLimit) return false;
  ScopeFrame local = frame;
  if (frame.locals) local.locals = *frame.locals;
  for (const auto& statement : block->list) {
    const bool ok = statement_pure(statement.get(), b, seen, depth + 1, local);
    // A null entry is not pure (statement_pure returns false), so bail out before declared_by
    // dereferences it. The declarations only matter when the block stays pure.
    if (!ok) return false;
    if (local.locals) declared_by(*statement, *local.locals);
  }
  return true;
}

// src/flow.js ak.ap: a statement that has no effect.
bool statement_pure(JN* a, Facts& b, Set& seen, int e, const ScopeFrame& frame) {
  if (!a || e > kLimit) return false;
  auto block = [&](JN* body) { return block_pure(body, b, seen, e + 1, frame); };
  auto expr = [&](JN* x) { return expression_ok(x, b, seen, e + 1); };
  switch (a->kind) {
    case JK::LocalDeclaration:
      for (const auto& x : a->list) {
        if (!expr(x.get())) return false;
      }
      return true;
    case JK::Assignment:
      for (const auto& target : a->list) {
        if (!target_safe(target.get(), b, frame, 0)) return false;
      }
      for (const auto& x : a->list2) {
        if (!expr(x.get())) return false;
      }
      return true;
    case JK::LocalFunction:
      return true;
    case JK::Return:
      if (!frame.allowed) return false;
      for (const auto& x : a->list) {
        if (!expr(x.get())) return false;
      }
      return true;
    case JK::Break: case JK::Continue:
      return frame.allowed;
    case JK::CallStatement:
      return expr(a->a.get());
    case JK::Do:
      return block(a->a.get());
    case JK::While:
      return expr(a->a.get()) && block(a->b.get());
    case JK::Repeat:
      return expr(a->b.get()) && block(a->a.get());
    case JK::NumericFor:
      return expr(a->a.get()) && expr(a->b.get()) && expr(a->c.get()) && block(a->d.get());
    case JK::GenericFor:
      for (const auto& x : a->list) {
        if (!expr(x.get())) return false;
      }
      return block(a->a.get());
    case JK::If:
      if (!expr(a->a.get()) || !block(a->b.get())) return false;
      for (const auto& clause : a->elifs) {
        if (!expr(clause.first.get()) || !block(clause.second.get())) return false;
      }
      return !a->els || block(a->els.get());
    default:
      return false;
  }
}

// src/flow.js ak.ab / ak.aa helpers: the cell set collected while `run` evaluates.
template <class F>
std::optional<Set> with_cells(Facts& b, F run) {
  Set cells;
  Set* saved = b.cells;
  b.cells = &cells;
  const bool ok = run();
  b.cells = saved;
  if (!ok) return std::nullopt;
  return cells;
}

}  // namespace

Facts::Facts(JN& chunk) {
  // src/flow.js ak.u: the facts table of a chunk.
  struct Record {
    int count = 0;
    int bare = 0;
    std::vector<std::pair<JN*, JN*>> valued;  // (value expression, statement it sits in)
  };
  std::map<const Binding*, Record> records;
  std::map<const Binding*, std::vector<JN*>> filled_lists;
  std::map<const Binding*, std::vector<JN*>> derived_lists;
  auto record = [&](const Binding* binding, JN* value, JN* at, bool is_bare) {
    if (!binding) return;
    Record& r = records[binding];
    r.count += 1;
    if (value) {
      r.valued.emplace_back(value, at);
    } else if (is_bare) {
      r.bare += 1;
    }
  };
  auto record_list = [&](JN* at, const std::vector<Binding*>& bindings, const std::vector<JN*>& expressions,
                         bool is_bare) {
    for (std::size_t i = 0; i < bindings.size(); ++i) {
      const bool matched = expressions.size() == bindings.size();
      record(bindings[i], matched ? expressions[i] : nullptr, at, is_bare);
    }
  };
  auto record_filled = [&](JN* target, JN* value) {
    for (JN* name : names_under(*target)) {
      if (!name->binding) continue;
      filled_lists[name->binding].push_back(value);
    }
  };
  auto record_derived = [&](const Binding* binding, const std::vector<JN*>& expressions) {
    if (!binding) return;
    std::vector<JN*>& out = derived_lists[binding];
    out.clear();
    for (JN* expression : expressions) {
      if (expression) out.push_back(expression);
    }
  };

  walk(chunk, [&](JN& node) {
    switch (node.kind) {
      case JK::LocalDeclaration: {
        std::vector<JN*> expressions;
        for (const auto& x : node.list) expressions.push_back(x.get());
        record_list(&node, node.bindings, expressions, expressions.empty());
        break;
      }
      case JK::LocalFunction:
        record(node.binding, node.a.get(), &node, false);
        break;
      case JK::Assignment: {
        const bool matched = node.list.size() == node.list2.size();
        for (std::size_t f = 0; f < node.list.size(); ++f) {
          JN* target = node.list[f].get();
          if (!target) continue;
          JN* value = matched ? node.list2[f].get() : nullptr;
          if (target->kind != JK::Name) {
            record_filled(target, value);
            continue;
          }
          record(target->binding, value, &node, false);
        }
        break;
      }
      case JK::NumericFor: {
        record(node.binding, nullptr, &node, false);
        std::vector<JN*> bounds = {node.a.get(), node.b.get(), node.c.get()};
        record_derived(node.binding, bounds);
        break;
      }
      case JK::GenericFor: {
        record_list(&node, node.bindings, {}, false);
        std::vector<JN*> expressions;
        for (const auto& x : node.list) expressions.push_back(x.get());
        for (const Binding* binding : node.bindings) record_derived(binding, expressions);
        break;
      }
      case JK::Function:
        record_list(&node, node.bindings, {}, false);
        break;
      default:
        break;
    }
    return true;
  });

  std::optional<Positions> layout;
  for (auto& [binding, r] : records) {
    if (r.valued.empty() || r.bare + static_cast<int>(r.valued.size()) != r.count) continue;
    std::vector<JN*> exprs;
    for (const auto& v : r.valued) exprs.push_back(v.first);
    callees[binding] = exprs;
    const auto& reads = binding->reads;
    bool reject = false;
    if (r.bare > 0 && !reads.empty()) {
      if (!layout) layout.emplace(chunk);
      bool any = false;
      for (const auto& v : r.valued) {
        bool all = true;
        for (JN* read : reads) {
          if (!layout->precedes(v.second, read)) {
            all = false;
            break;
          }
        }
        if (all) {
          any = true;
          break;
        }
      }
      reject = !any;
    }
    if (!reject) values[binding] = exprs;
  }
  for (auto& [binding, list] : derived_lists) {
    const auto found = records.find(binding);
    // JS: a derived entry is deleted only for a recorded binding that is not a single bare-free name.
    const bool dropped = found != records.end()
        && (found->second.count != 1 || !found->second.valued.empty());
    if (!dropped) derived[binding] = list;
  }
  for (auto& [binding, list] : filled_lists) filled[binding] = list;
}

const std::vector<JN*>* Facts::values_of(const Binding* binding) const {
  if (!binding) return nullptr;
  const auto found = values.find(binding);
  return found == values.end() ? nullptr : &found->second;
}

const std::vector<JN*>* Facts::callees_of(const Binding* binding) const {
  if (!binding) return nullptr;
  const auto found = callees.find(binding);
  return found == callees.end() ? nullptr : &found->second;
}

const std::vector<JN*>* Facts::filled_of(const Binding* binding) const {
  if (!binding) return nullptr;
  const auto found = filled.find(binding);
  return found == filled.end() ? nullptr : &found->second;
}

const std::vector<JN*>* Facts::values_or_derived(const Binding* binding) const {
  if (const auto* direct = values_of(binding)) return direct;
  if (!binding) return nullptr;
  const auto found = derived.find(binding);
  return found == derived.end() ? nullptr : &found->second;
}

bool Facts::pure_value(JN* expression) {
  Set fresh;
  return value_pure(expression, *this, fresh, 0);
}

bool expression_quiet(JN* expression, Facts& facts) {
  Set fresh;
  return expression_ok(expression, facts, fresh, 0);
}

bool expression_pure(JN* expression, Facts& facts) {
  return expression_quiet(expression, facts) && !calls_with_reads(*expression, facts);
}

bool call_stable(JN* expression, Facts& facts) { return call_stable_impl(expression, facts); }

bool sealed_function(JN* function, Facts& facts) { return sealed(*function, facts); }

std::vector<const Binding*> alias_chain(JN* expression, Facts& facts) {
  std::vector<const Binding*> chain;
  collect_chain(expression, facts, chain);
  return chain;
}

std::optional<std::set<const Binding*>> quiet_cells(JN* expression, Facts& facts) {
  return with_cells(facts, [&] { return expression_quiet(expression, facts); });
}

std::optional<std::set<const Binding*>> target_cells(JN* expression, Facts& facts) {
  return with_cells(facts, [&] { return target_safe(expression, facts, ScopeFrame{false, std::nullopt}, 0); });
}

}  // namespace js
}  // namespace prometheus
