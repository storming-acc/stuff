#include "decoder.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

#include "copy_chains.hpp"
#include "effects.hpp"
#include "positions.hpp"

namespace prometheus {
namespace decoder {
namespace {

using V = runtime::Value;
using Values = std::vector<V>;
using BindingSet = js::BindingSet;
using JK = js::JK;
using JN = js::JN;
using Binding = js::Binding;

// flow.js `ac`: the globals a decoder may read.
const std::set<js::S>& readable_globals() {
  static const std::set<js::S> names = [] {
    std::set<js::S> out;
    for (const char* name : {"string", "table", "math", "bit", "bit32", "utf8", "type", "tostring",
                             "tonumber", "select", "unpack", "ipairs", "pairs", "next", "rawget",
                             "rawset", "rawequal", "rawlen", "setmetatable", "getmetatable", "assert",
                             "pcall", "_VERSION", "_ENV"}) {
      out.insert(js::S(name, name + std::char_traits<char>::length(name)));
    }
    return out;
  }();
  return names;
}

// flow.js `ae`: a value that is a literal (nil, boolean, number or string).
bool is_primitive(const V& v) {
  return std::holds_alternative<std::monostate>(v) || std::holds_alternative<bool>(v) ||
         std::holds_alternative<double>(v) || std::holds_alternative<std::string>(v);
}

bool is_nil(const V& v) { return std::holds_alternative<std::monostate>(v); }

// Lua truthiness (flow.js `h.truthy`).
bool truthy(const V& v) {
  if (is_nil(v)) return false;
  if (const bool* b = std::get_if<bool>(&v)) return *b;
  return true;
}

// The identity of a table or function value, for the JavaScript object sets; null for others.
const void* identity(const V& v) {
  if (const auto* t = std::get_if<runtime::Table*>(&v)) return *t;
  if (const auto* f = std::get_if<runtime::Function*>(&v)) return *f;
  return nullptr;
}

// JavaScript `===` between two values (NaN is not equal to itself, as in flow.js).
bool same_value(const V& a, const V& b) {
  if (a.index() != b.index()) return false;
  if (const double* x = std::get_if<double>(&a)) {
    const double y = std::get<double>(b);
    return *x == y || (std::isnan(*x) && std::isnan(y));
  }
  return a == b;
}

// Lua strings are byte strings in the runtime (one char per byte, as in flow.js), while names
// and literal nodes are UTF-16. Bytes map to code units 1:1 so that string.len/sub/byte agree
// with the reference; units above 0xFF (only possible from non-Latin-1 source text) are kept as
// UTF-8 sequences.
std::string to_utf8(const js::S& text) {
  std::string out;
  for (char16_t unit : text) {
    if (unit < 0x100) {
      out += static_cast<char>(unit);
    } else if (unit < 0x800) {
      out += static_cast<char>(0xC0 | (unit >> 6));
      out += static_cast<char>(0x80 | (unit & 0x3F));
    } else {
      out += static_cast<char>(0xE0 | (unit >> 12));
      out += static_cast<char>(0x80 | ((unit >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (unit & 0x3F));
    }
  }
  return out;
}

js::S to_utf16(const std::string& text) {
  js::S out;
  for (char c : text) out += static_cast<char16_t>(static_cast<unsigned char>(c));
  return out;
}

// flow.js `m.j` (module q, `k`): a literal node, or a parenthesised literal.
bool is_literal_node(const JN* node) {
  if (!node) return false;
  switch (node->kind) {
    case JK::Nil: case JK::True: case JK::False: case JK::Number: case JK::String:
      return true;
    case JK::Paren:
      return is_literal_node(node->a.get());
    default:
      return false;
  }
}

// flow.js `m.An` (module q, `m`): the literal node for a value, or null.
js::NP literal_node(const V& v) {
  if (is_nil(v)) return js::NP(new JN(JK::Nil));
  if (const bool* b = std::get_if<bool>(&v)) return js::NP(new JN(*b ? JK::True : JK::False));
  if (const double* d = std::get_if<double>(&v)) {
    js::NP node(new JN(JK::Number));
    node->num = *d;
    return node;
  }
  if (const std::string* s = std::get_if<std::string>(&v)) {
    js::NP node(new JN(JK::String));
    node->str = to_utf16(*s);
    return node;
  }
  return nullptr;
}

// flow.js `unparen` (module `ai` of the resolver): strips parentheses.
const JN* unparen(const JN* node) {
  while (node && node->kind == JK::Paren) node = node->a.get();
  return node;
}

// flow.js `u` (module j, `c`): a binding that is local (not a global).
bool is_local(const Binding* binding) { return binding && binding->kind != Binding::Kind::Global; }

// flow.js traversal `walk`: pre-order; `enter` returning false skips the node's children.
void walk(const JN& node, const std::function<bool(const JN&)>& enter) {
  if (!enter(node)) return;
  js::for_each_child(const_cast<JN&>(node), [&](js::NP& child) {
    if (child) walk(*child, enter);
  });
}

}  // namespace

struct Evaluator::Impl {
  // Result of JS evaluate(): {ok, value} or {ok, values}.
  struct Eval {
    bool ok = false;
    V value;
    std::optional<Values> values;
  };
  struct Holder {
    const JN* value = nullptr;
    const JN* statement = nullptr;
  };
  struct CallResult {
    bool ok = false;
    Values values;
  };

  JN& chunk;
  evaluator::Machine rt;
  std::map<const Binding*, V> values;  // flow.js `values`: binding -> value
  std::set<const Binding*> declared;
  std::vector<Declaration> declarations;
  std::size_t failures = 0;
  std::vector<const JN*> skipped_statements;
  std::set<const JN*> be;  // statements that ran successfully
  std::set<const Binding*> unfoldable_set;
  std::map<const Binding*, runtime::Cell*> cells;
  std::set<const Binding*> tainted_set;
  std::map<const Binding*, std::size_t> ke;  // binding -> index of its last writing statement
  std::size_t point = 0;
  const BindingSet* me = nullptr;      // flow.js `me`: the writes of the statement being run
  std::optional<std::set<const void*>> dirty;  // flow.js `dirty` (objects and bindings)
  int depth = 0;
  bool live = false;
  bool copying = false;
  std::set<const void*> impure;
  std::set<runtime::Table*> caches;
  std::unique_ptr<js::Positions> positions;
  std::optional<std::map<const Binding*, std::optional<Holder>>> holders;
  std::set<const JN*> executed;
  copychains::SingleAssignments single;  // flow.js `W`
  std::map<const Binding*, const Binding*> copies;  // flow.js `copies`
  std::set<const Binding*> reading;
  std::unique_ptr<js::Writes> summary;

  Impl(JN& block, long step_limit) : chunk(block), rt(makeOptions(step_limit)) {}

  static evaluator::Options makeOptions(long step_limit) {
    evaluator::Options options;
    options.step_limit = step_limit;
    return options;
  }

  // ----- helpers -----------------------------------------------------------------------------

  // flow.js protect(fn): runs fn; on any error the steps counter is restored.
  template <class R, class F>
  std::pair<bool, R> protect(F&& fn) {
    const long saved = rt.steps();
    try {
      return {true, fn()};
    } catch (...) {
      rt.set_steps(saved);
      return {false, R{}};
    }
  }

  // flow.js this.scope.lookup(name) (note, Ir).
  runtime::Cell* root_lookup(const js::S& name) { return rt.root_cell(to_utf8(name)); }

  // flow.js `aa`: the copy-chain value of a binding, or null.
  const JN* copy_value(const Binding* binding) const { return copychains::lookup(single, binding); }

  // ----- 1. statement facts ------------------------------------------------------------------

  // flow.js Gn: whether a node contains varargs (outside nested functions).
  bool contains_vararg(const JN* node) {
    if (!node) return false;
    if (node->kind == JK::Vararg) return true;
    if (node->kind == JK::Function) return false;
    bool found = false;
    js::for_each_child(const_cast<JN&>(*node), [&](js::NP& child) {
      if (!found && child && contains_vararg(child.get())) found = true;
    });
    return found;
  }

  // flow.js Er: whether the statement only reads names the decoder can run (declared here, or
  // globals in `ac`), and has no varargs.
  bool runnable(const JN& statement) {
    if (contains_vararg(&statement)) return false;
    const BindingSet local = js::declared_bindings(const_cast<JN&>(statement));
    bool ok = true;
    walk(statement, [&](const JN& node) {
      if (!ok) return false;
      if (node.kind != JK::Name) return true;
      const Binding* binding = node.binding;
      if (!binding) {
        ok = false;
        return false;
      }
      if (binding->kind == Binding::Kind::Global) {
        if (!readable_globals().count(binding->name)) ok = false;
        return true;
      }
      if (!declared.count(binding) && !local.count(binding)) {
        ok = false;
        return false;
      }
      return true;
    });
    return ok;
  }

  // flow.js Ar: records the bindings a local declaration introduces.
  void record_declarations(const JN& statement) {
    if (statement.kind == JK::LocalDeclaration) {
      for (std::size_t i = 0; i < statement.bindings.size(); ++i) {
        note(statement.bindings[i], statement.names[i]);
      }
    } else if (statement.kind == JK::LocalFunction && statement.binding) {
      note(statement.binding, statement.str);
    }
  }

  // flow.js note(binding, name).
  void note(const Binding* binding, const js::S& name) {
    if (!binding) return;
    declarations.push_back({binding, name});
    declared.insert(binding);
    if (runtime::Cell* cell = root_lookup(name)) cells[binding] = cell;
  }

  // flow.js Ir: the values of the declared names after the run.
  void collect_values() {
    std::map<js::S, const Binding*> by_name;
    for (const Declaration& d : declarations) {
      runtime::Cell* cell = root_lookup(d.name);
      if (!cell) continue;
      auto previous = by_name.find(d.name);
      if (previous != by_name.end()) unfoldable_set.insert(previous->second);
      by_name[d.name] = d.binding;
      values[d.binding] = cell->value;
    }
  }

  // flow.js Or: the writes of each top-level statement; records the last writer of each binding.
  std::vector<BindingSet> writes_by_statement(const std::vector<js::NP>& statements) {
    std::vector<BindingSet> out;
    out.reserve(statements.size());
    for (std::size_t index = 0; index < statements.size(); ++index) {
      BindingSet writes = js::collect_writes(*statements[index], true, nullptr, nullptr);
      for (const Binding* binding : writes) ke[binding] = index;
      out.push_back(std::move(writes));
    }
    return out;
  }

  // flow.js Ue: taints every binding the statement touches.
  void taint_statement(const JN& statement) {
    for (const Binding* binding : touched(statement)) tainted_set.insert(binding);
  }

  // flow.js Kn: the bindings a statement writes, including those written by functions it reads.
  BindingSet touched(const JN& statement) {
    BindingSet reads = js::collect_reads(const_cast<JN&>(statement), true);
    BindingSet out = summary->writes_of_node(const_cast<JN&>(statement), reads);
    for (const Binding* binding : reads) {
      auto cell = cells.find(binding);
      const V value = cell == cells.end() ? V() : cell->second->value;
      const JN* body = function_node(value);
      if (!body) continue;
      for (const Binding* written : summary->writes_of(body)) out.insert(written);
    }
    return out;
  }

  // flow.js Tr: taints the writes of a statement when it reads a tainted binding (else untaints).
  void track_statement(const JN& statement) {
    const BindingSet writes = js::collect_writes(const_cast<JN&>(statement), false, nullptr, nullptr);
    if (writes.empty()) return;
    bool reads_tainted = false;
    for (const Binding* binding : js::collect_reads(const_cast<JN&>(statement), false)) {
      if (tainted_set.count(binding)) {
        reads_tainted = true;
        break;
      }
    }
    for (const Binding* binding : writes) {
      if (reads_tainted) {
        tainted_set.insert(binding);
      } else {
        tainted_set.erase(binding);
      }
    }
  }

  // flow.js usable(binding).
  bool usable(const Binding* binding) {
    if (!binding || tainted_set.count(binding) || (me && me->count(binding))) return false;
    if (depth == 0) return true;
    // flow.js: (Ke.has(a) ? Ke.get(a) : -1) < point
    auto found = ke.find(binding);
    if (found == ke.end()) return true;
    return found->second < point;
  }

  // flow.js indexUses: marks the names used as indexes or call bases; returns the calls with arguments.
  std::vector<const JN*> index_uses() {
    executed.clear();
    std::set<const JN*> bases;
    std::vector<const JN*> calls;
    bool known = false;
    for (const js::NP& statement : chunk.list) {
      known = be.count(statement.get()) > 0;
      walk(*statement, [&](const JN& node) {
        if (node.kind == JK::Name) {
          if (known) executed.insert(&node);
          return true;
        }
        if (node.kind == JK::Call && !node.list.empty()) calls.push_back(&node);
        if (known) return true;
        if (node.kind == JK::Index || node.kind == JK::Call || node.kind == JK::MethodCall) {
          const JN* base = node.a.get();
          if (base && base->kind == JK::Name) bases.insert(base);
        } else if (node.kind == JK::Assignment) {
          for (const js::NP& target : node.list) {
            if (target->kind != JK::Index) continue;
            const JN* root = target->a.get();
            while (root && root->kind == JK::Index) root = root->a.get();
            if (root && root->kind == JK::Name && root->binding) unfoldable_set.insert(root->binding);
          }
        }
        return true;
      });
    }
    for (const auto& [binding, value] : values) {
      for (const JN* use : binding->writes) {
        if (!executed.count(use)) {
          unfoldable_set.insert(binding);
          break;
        }
      }
      if (is_primitive(value)) continue;
      for (const JN* use : binding->reads) {
        if (!executed.count(use) && !bases.count(use)) {
          unfoldable_set.insert(binding);
          break;
        }
      }
    }
    return calls;
  }

  // flow.js lookup(binding): the recorded value unless the binding is unfoldable or tainted.
  const V* lookup_value(const Binding* binding) {
    if (!binding || unfoldable_set.count(binding) || tainted_set.count(binding)) return nullptr;
    auto found = values.find(binding);
    return found == values.end() ? nullptr : &found->second;
  }

  // ----- 2. evaluation ------------------------------------------------------------------------

  // flow.js Wn(binding, depth): the value of a binding from its single writing expression.
  Eval binding_value(const Binding* binding, int level) {
    if (!binding || binding->kind == Binding::Kind::Global) return {};
    if (reading.count(binding) || unfoldable_set.count(binding)) return {};
    if (tainted_set.count(binding)) return {};
    const JN* expression = copy_value(binding);
    if (!expression) return {};
    if (!(is_literal_node(expression) && binding->writes.empty()) && expression->kind != JK::Function &&
        expression->kind != JK::Name) {
      return {};
    }
    reading.insert(binding);
    Eval result = evaluate(expression, level + 1);
    reading.erase(binding);
    return result;
  }

  // flow.js Vn(node, result, depth): when the copy analysis can follow a name, retries through it.
  Eval retry_copy(const JN& node, Eval result, int level) {
    if (result.ok || !copying) return result;
    const Binding* binding = node.binding;
    if (!binding || reading.count(binding)) return result;
    const JN* source = copy_source(&node);
    if (!source) return result;
    reading.insert(binding);
    Eval retried = evaluate(source, level + 1);
    reading.erase(binding);
    return retried;
  }

  // flow.js evaluate(node, depth).
  Eval evaluate(const JN* node, int level = 0) {
    if (!node || level > 64) return {};
    switch (node->kind) {
      case JK::Nil:
        return {true, V(), std::nullopt};
      case JK::True:
        return {true, V(true), std::nullopt};
      case JK::False:
        return {true, V(false), std::nullopt};
      case JK::Number:
        return {true, V(node->num), std::nullopt};
      case JK::String:
        return {true, V(to_utf8(node->str)), std::nullopt};
      case JK::Paren:
        return evaluate(node->a.get(), level + 1);
      case JK::Function: {
        auto made = protect<V>([&] { return rt.function_value(*node); });
        return made.first ? Eval{true, made.second, std::nullopt} : Eval{};
      }
      case JK::Name: {
        const Binding* binding = node->binding;
        if (binding && binding->kind == Binding::Kind::Global) {
          if (!readable_globals().count(binding->name)) return {};
          const V value = rt.globals_table()->get(V(to_utf8(binding->name)));
          return {true, value, std::nullopt};
        }
        if (live) {
          auto cell = cells.find(binding);
          if (cell != cells.end() && cell->second && usable(binding)) {
            return {true, cell->second->value, std::nullopt};
          }
          return retry_copy(*node, binding_value(binding, level), level);
        }
        if (const V* value = lookup_value(binding)) return {true, *value, std::nullopt};
        return retry_copy(*node, binding_value(binding, level), level);
      }
      case JK::Table:
        return table_value(*node, level);
      case JK::Index: {
        if (held_in_dirty(node->a.get())) return {};
        Eval base = evaluate(node->a.get(), level + 1);
        Eval key = evaluate(node->b.get(), level + 1);
        if (!base.ok || !key.ok) return {};
        if (!std::holds_alternative<runtime::Table*>(base.value)) return {};
        if (dirty_has(base.value)) return {};
        auto indexed = protect<V>([&] { return rt.index_value(base.value, key.value); });
        return indexed.first ? Eval{true, indexed.second, std::nullopt} : Eval{};
      }
      case JK::Binary:
        return binary_value(*node, level);
      case JK::Unary: {
        Eval operand = evaluate(node->a.get(), level + 1);
        if (!operand.ok) return {};
        const std::string op = to_utf8(node->str);
        auto applied = protect<V>([&]() -> V {
          if (op == "-") return rt.negate_value(operand.value);
          if (op == "not") return V(!truthy(operand.value));
          return rt.length_value(operand.value);
        });
        return applied.first ? Eval{true, applied.second, std::nullopt} : Eval{};
      }
      case JK::Call: {
        Eval callee = evaluate(node->a.get(), level + 1);
        if (!callee.ok || !rt.is_callable(callee.value)) return {};
        if (writes_function(callee.value)) return {};
        Eval args = expressions(node->list, level + 1);
        return args.ok ? call_value(callee.value, args.values.value_or(Values{})) : Eval{};
      }
      case JK::MethodCall: {
        if (held_in_dirty(node->a.get())) return {};
        Eval base = evaluate(node->a.get(), level + 1);
        if (!base.ok || dirty_has(base.value)) return {};
        Eval args = expressions(node->list, level + 1);
        if (!args.ok) return {};
        const V method = V(to_utf8(node->str));
        auto found = protect<V>([&] { return rt.index_value(base.value, method); });
        if (!found.first || !rt.is_callable(found.second)) return {};
        if (writes_function(found.second)) return {};
        Values values{base.value};
        for (const V& value : args.values.value_or(Values{})) values.push_back(value);
        return call_value(found.second, values);
      }
      default:
        return {};
    }
  }

  // flow.js Table case of evaluate.
  Eval table_value(const JN& node, int level) {
    runtime::Table* table = rt.new_table();
    double next = 1;
    for (std::size_t index = 0; index < node.list.size(); ++index) {
      const JN& entry = *node.list[index];
      if (entry.ekey) {
        Eval key = evaluate(entry.a.get(), level + 1);
        Eval value = evaluate(entry.b.get(), level + 1);
        if (!key.ok || !value.ok || is_nil(key.value)) return {};
        auto stored = protect<bool>([&] {
          table->set(key.value, value.value);
          return true;
        });
        if (!stored.first) return {};
        continue;
      }
      Eval value = evaluate(entry.b.get(), level + 1);
      if (!value.ok) return {};
      const bool last = index == node.list.size() - 1;
      Values items = last && value.values ? *value.values : Values{value.value};
      for (const V& item : items) {
        table->set(V(next), item);
        next += 1;
      }
    }
    return {true, V(table), std::nullopt};
  }

  // flow.js binary case of evaluate.
  Eval binary_value(const JN& node, int level) {
    const std::string op = to_utf8(node.str);
    if (op == "and" || op == "or") {
      Eval left = evaluate(node.a.get(), level + 1);
      if (!left.ok) return {};
      const bool choose_right = op == "and" ? truthy(left.value) : !truthy(left.value);
      return choose_right ? evaluate(node.b.get(), level + 1) : left;
    }
    Eval left = evaluate(node.a.get(), level + 1);
    Eval right = evaluate(node.b.get(), level + 1);
    if (!left.ok || !right.ok) return {};
    auto applied = protect<V>([&] { return apply_binary(op, left.value, right.value); });
    return applied.first ? Eval{true, applied.second, std::nullopt} : Eval{};
  }

  // flow.js Rr(op, a, b).
  V apply_binary(const std::string& op, const V& a, const V& b) {
    if (op == "..") return rt.concat_value(a, b);
    if (op == "==") return V(rt.equals_value(a, b));
    if (op == "~=") return V(!rt.equals_value(a, b));
    if (op == "<") return V(rt.less_value(a, b));
    if (op == ">") return V(rt.less_value(b, a));
    if (op == "<=") return V(rt.less_equal_value(a, b));
    if (op == ">=") return V(rt.less_equal_value(b, a));
    return rt.arith_value(op, a, b);
  }

  // flow.js Xn(expressions, depth): the values of an expression list (the last may expand).
  Eval expressions(const std::vector<js::NP>& list, int level) {
    Values out;
    for (std::size_t index = 0; index < list.size(); ++index) {
      Eval item = evaluate(list[index].get(), level);
      if (!item.ok) return {};
      if (index == list.size() - 1 && item.values) {
        for (const V& value : *item.values) out.push_back(value);
      } else {
        out.push_back(item.value);
      }
    }
    return {true, V(), std::move(out)};
  }

  // flow.js Ve(fn, args): a recorded call. Tables written by the call become caches.
  Eval call_value(const V& fn, const Values& args) {
    if (impure.count(identity(fn))) return {};
    Eval result;
    runtime::Frame frame = runtime::record([&] { result = attempt_call(fn, args); });
    if (result.ok) {
      for (runtime::Object* object : frame.writes) {
        if (auto* table = dynamic_cast<runtime::Table*>(object)) caches.insert(table);
      }
    }
    return result;
  }

  // flow.js Dr(fn, args): calls twice; accepts the result only when the second run agrees.
  Eval attempt_call(const V& fn, const Values& args) {
    const std::size_t swallows_before = static_cast<std::size_t>(rt.swallows());
    std::pair<bool, CallResult> first;
    runtime::Frame frame = runtime::attempt([&] { first = run_protected(fn, args); });
    const CallResult& e = first.second;
    if (!first.first || !e.ok || static_cast<std::size_t>(rt.swallows()) != swallows_before) {
      runtime::undo(frame);
      return {};
    }
    std::pair<bool, CallResult> second;
    runtime::Frame again = runtime::attempt([&] { second = run_protected(fn, args); });
    const CallResult& g = second.second;
    runtime::undo(again);
    bool stable = second.first && g.ok && !again.escaped && e.values.size() == g.values.size();
    for (std::size_t index = 0; stable && index < e.values.size(); ++index) {
      const V& x = e.values[index];
      if (!is_primitive(x) || !same_value(x, g.values[index])) stable = false;
    }
    if (!stable) {
      runtime::undo(frame);
      return {};
    }
    runtime::commit(frame);
    const V value = e.values.empty() ? V() : e.values[0];
    return {true, value, e.values};
  }

  std::pair<bool, CallResult> run_protected(const V& fn, const Values& args) {
    return protect<CallResult>([&] {
      CallResult out;
      out.ok = true;
      out.values = rt.call(fn, args);
      return out;
    });
  }

  // flow.js We(fn): whether calling the closure would write a binding that the decoder cannot track.
  bool writes_function(const V& fn) {
    const JN* body = function_node(fn);
    if (!body) return false;
    for (const Binding* binding : summary->free_reads(body)) {
      if (!usable(binding) || (dirty && dirty->count(binding))) return true;
    }
    return false;
  }

  // flow.js Yn(value): the value is in the dirty set.
  bool dirty_has(const V& value) const {
    if (!dirty) return false;
    const void* id = identity(value);
    return id && dirty->count(id);
  }

  // flow.js Hn(node): the node names a binding in the dirty set.
  bool held_in_dirty(const JN* node) const {
    if (!dirty) return false;
    const JN* inner = unparen(node);
    return inner && inner->kind == JK::Name && dirty->count(inner->binding);
  }

  // flow.js function value of a closure (its Function node), or null.
  const JN* function_node(const V& value) { return rt.function_node(value); }

  // flow.js ye(node): the value a copy chain assigns to a local, when it precedes the node.
  const JN* copy_source(const JN* node) {
    const JN* inner = unparen(node);
    if (!inner || inner->kind != JK::Name) return nullptr;
    const Binding* binding = inner->binding;
    if (!is_local(binding) || binding->writes.size() > 1) return nullptr;
    const auto& table = holders_table();
    auto found = table.find(binding);
    if (found == table.end() || !found->second) return nullptr;
    if (!positions) positions = std::make_unique<js::Positions>(chunk);
    if (!positions->precedes(found->second->statement, inner)) return nullptr;
    return found->second->value;
  }

  // flow.js Pr(): the single local declaration or assignment of each binding (null when repeated).
  const std::map<const Binding*, std::optional<Holder>>& holders_table() {
    if (holders) return *holders;
    std::map<const Binding*, std::optional<Holder>> table;
    auto record_holder = [&](const Binding* binding, const JN* value, const JN* statement) {
      if (!binding || !value) return;
      if (table.count(binding)) {
        table[binding] = std::nullopt;
      } else {
        table[binding] = Holder{value, statement};
      }
    };
    walk(chunk, [&](const JN& node) {
      if (node.kind == JK::LocalDeclaration) {
        if (node.list.size() == node.names.size()) {
          for (std::size_t i = 0; i < node.bindings.size(); ++i) {
            record_holder(node.bindings[i], node.list[i].get(), &node);
          }
        }
      } else if (node.kind == JK::Assignment) {
        if (node.list.size() == node.list2.size()) {
          for (std::size_t i = 0; i < node.list.size(); ++i) {
            const JN* target = node.list[i].get();
            if (target->kind == JK::Name) record_holder(target->binding, node.list2[i].get(), &node);
          }
        }
      }
      return true;
    });
    holders = std::move(table);
    return *holders;
  }

  // flow.js Zn(node): the value of a node, following copy chains up to 8 steps.
  Eval evaluate_copies(const JN* node) {
    const bool saved = copying;
    copying = true;
    Eval out;
    const JN* current = node;
    for (int step = 0; step <= 8; ++step) {
      Eval attempt = evaluate(current);
      if (attempt.ok) {
        out = attempt;
        break;
      }
      const JN* next = copy_source(current);
      if (!next) break;
      current = next;
    }
    copying = saved;
    return out;
  }

  // flow.js Jn(node, predicate): a value satisfying the predicate, found through copy chains.
  std::optional<V> find_value(const JN* node, const std::function<bool(const V&, const Binding*)>& ok) {
    const JN* current = node;
    for (int step = 0; step <= 8 && current; ++step) {
      current = unparen(current);
      if (!current) return std::nullopt;
      Eval result = evaluate(current);
      if (result.ok) {
        if (ok(result.value, nullptr)) return result.value;
        return std::nullopt;
      }
      if (current->kind != JK::Name || !is_local(current->binding)) return std::nullopt;
      auto known = values.find(current->binding);
      if (known != values.end() && ok(known->second, current->binding)) return known->second;
      current = copy_source(current);
    }
    return std::nullopt;
  }

  // flow.js jr(node): a closure whose writes have all been executed (or no binding).
  std::optional<V> callable_closure(const JN* node) {
    return find_value(node, [&](const V& value, const Binding* binding) {
      if (!function_node(value)) return false;
      if (!binding) return true;
      for (const JN* write : binding->writes) {
        if (!executed.count(write)) return false;
      }
      return true;
    });
  }

  // flow.js Qn(value, depth): a table that is cached, or reaches a cached table through __index.
  bool is_cached_table(const V& value, int level = 0) {
    const auto* table = std::get_if<runtime::Table*>(&value);
    if (!table || level > 8) return false;
    if (caches.count(*table)) return true;
    runtime::Table* meta = (*table)->metatable;
    if (!meta) return false;
    return is_cached_table(meta->get(V(std::string("__index"))), level + 1);
  }

  // flow.js zr(node): a cached table reached through the node.
  std::optional<V> cached_table(const JN* node) {
    return find_value(node, [&](const V& value, const Binding*) { return is_cached_table(value); });
  }

  // flow.js Gr(node): the literal an index into a cached table folds to, or null.
  js::NP fold_index(const JN& node) {
    if (caches.empty() || node.kind != JK::Index) return nullptr;
    Eval key = expression_value(node.b.get());
    if (!key.ok || is_nil(key.value)) return nullptr;
    std::optional<V> base = cached_table(node.a.get());
    if (!base) return nullptr;
    auto found = protect<V>([&] { return rt.index_value(*base, key.value); });
    if (!found.first || !is_primitive(found.second) || is_nil(found.second)) return nullptr;
    return literal_node(found.second);
  }

  // flow.js Zn used by Gr and Br.
  Eval expression_value(const JN* node) { return evaluate_copies(node); }

  // flow.js Kr(node, single).
  js::NP fold_expression(const JN& node, bool single) {
    if (is_literal_node(&node)) return nullptr;
    Eval result = evaluate(&node);
    if (!result.ok || !is_primitive(result.value) || is_nil(result.value)) return nullptr;
    if (single && result.values && result.values->size() != 1) return nullptr;
    return literal_node(result.value);
  }

  // ----- 5. the 03-str fold walk (flow.js aa: foldStatement, ba) ------------------------------

  using DirtySet = std::optional<std::set<const void*>>;

  // flow.js aq(evaluator, node): the value of a node when it evaluates, else none.
  std::optional<V> plain_value(const JN* node) {
    Eval result = evaluate(node);
    if (!result.ok) return std::nullopt;
    return result.value;
  }

  // flow.js ao: the node without its parentheses.
  static const JN* unparen(const JN* node) {
    while (node && node->kind == JK::Paren) node = node->a.get();
    return node;
  }

  // flow.js D: a name that is a global (no binding, or a binding of the global kind).
  static bool is_global_name(const JN* node) {
    return node && node->kind == JK::Name &&
           (!node->binding || node->binding->kind == Binding::Kind::Global);
  }

  // flow.js al: the name at the root of an index or call base.
  static const JN* root_name(const JN* node) {
    const JN* b = node;
    for (;;) {
      if (!b) return nullptr;
      if (b->kind == JK::Paren) {
        b = b->a.get();
      } else if (b->kind == JK::Index) {
        b = b->a.get();
      } else {
        return b->kind == JK::Name ? b : nullptr;
      }
    }
  }

  // flow.js ap: a function or table constructor, through parentheses.
  static bool is_constructor(const JN* node) {
    const JN* b = unparen(node);
    return b && (b->kind == JK::Function || b->kind == JK::Table);
  }

  // flow.js an: a constructor, or a base rooted at a name that is not global.
  static bool is_local_rooted(const JN* node) {
    if (is_constructor(node)) return true;
    const JN* name = root_name(node);
    return name && !is_global_name(name);
  }

  // flow.js am: a literal, or a table constructor whose items and keys are all such values.
  static bool is_plain_value(const JN* node) {
    if (!node) return false;
    if (is_literal_node(node)) return true;
    if (node->kind == JK::Paren) return is_plain_value(node->a.get());
    if (node->kind != JK::Table) return false;
    for (const auto& entry : node->list) {
      if (!entry->ekey) {
        if (!is_plain_value(entry->b.get())) return false;
      } else if (!(is_literal_node(entry->a.get()) && is_plain_value(entry->b.get()))) {
        return false;
      }
    }
    return true;
  }

  // flow.js ar: a constructor, or a name whose single-assignment value (or index base) reaches one.
  bool reaches_constructor(const JN* node, std::set<const JN*>& seen) {
    const JN* e = unparen(node);
    if (!e || seen.count(e)) return false;
    seen.insert(e);
    if (e->kind == JK::Function || e->kind == JK::Table) return true;
    if (e->kind == JK::Name) {
      if (is_global_name(e) || !e->binding) return false;
      return reaches_constructor(copy_value(e->binding), seen);
    }
    if (e->kind == JK::Index) return reaches_constructor(e->a.get(), seen);
    return false;
  }

  // flow.js as: a value that is a table (or a function), either by its copy chain or its value.
  bool is_constructed(const JN* node, bool table) {
    std::set<const JN*> seen;
    if (reaches_constructor(node, seen)) return true;
    std::optional<V> value = plain_value(node);
    if (!value) return false;
    if (table) return std::holds_alternative<runtime::Table*>(*value);
    // flow.js av tests `instanceof LuaFunction`: builtins are plain JS functions and do not count.
    if (!std::holds_alternative<runtime::Function*>(*value)) return false;
    const runtime::Function* fn = std::get<runtime::Function*>(*value);
    return fn && fn->is_closure();
  }

  // flow.js au: a key present in a table or, through __index tables, in the table's chain.
  static bool chain_has(runtime::Table* table, const V& key) {
    std::set<runtime::Table*> seen;
    runtime::Table* current = table;
    while (current && !seen.count(current)) {
      seen.insert(current);
      if (!is_nil(current->get(key))) return true;
      runtime::Table* meta = current->metatable;
      if (!meta) return false;
      const V next = meta->get(V(std::string("__index")));
      if (!std::holds_alternative<runtime::Table*>(next)) return false;
      current = std::get<runtime::Table*>(next);
    }
    return false;
  }

  // flow.js at(node): the index reads a key that the base table holds.
  bool index_is_defined(const JN& node) {
    std::optional<V> base = plain_value(node.a.get());
    if (!base || !std::holds_alternative<runtime::Table*>(*base)) return false;
    std::optional<V> key = plain_value(node.b.get());
    if (!key || is_nil(*key)) return false;
    return chain_has(std::get<runtime::Table*>(*base), *key);
  }

  // flow.js av: an index or a call that the sweep may replace by its value.
  bool is_foldable(const JN& node) {
    if (node.kind == JK::Index) {
      if (node.b && node.b->kind == JK::String) return false;
      if (!is_local_rooted(node.a.get()) || !is_constructed(node.a.get(), true)) return false;
      return index_is_defined(node);
    }
    if (node.kind == JK::Call) {
      if (!is_local_rooted(node.a.get()) || !is_constructed(node.a.get(), false)) return false;
      for (const auto& arg : node.list) {
        if (!is_plain_value(arg.get())) return false;
      }
      return true;
    }
    return false;
  }

  // flow.js ax(loop): the tables and bindings a loop may change through its calls.
  DirtySet loop_dirty(JN& loop) {
    std::set<const void*> out;
    auto note_argument = [&](const JN* raw) {
      const JN* e = unparen(raw);
      if (!e) return;
      if (e->kind == JK::Name) {
        if (!e->binding) return;
        auto cell = cells.find(e->binding);
        if (cell != cells.end() && cell->second) {
          if (const auto* table = std::get_if<runtime::Table*>(&cell->second->value)) {
            out.insert(e->binding);
            out.insert(*table);
          }
        }
        return;
      }
      std::optional<V> value = plain_value(raw);
      if (value) {
        if (const auto* table = std::get_if<runtime::Table*>(&*value)) out.insert(*table);
      }
    };
    std::function<void(JN&)> visit = [&](JN& node) {
      if (node.kind == JK::Call) {
        for (const auto& arg : node.list) note_argument(arg.get());
      } else if (node.kind == JK::MethodCall) {
        note_argument(node.a.get());
        for (const auto& arg : node.list) note_argument(arg.get());
      }
      for_each_child(node, [&](js::NP& child) {
        if (child) visit(*child);
      });
    };
    visit(loop);
    return out;
  }

  struct FoldCount {
    std::size_t folded = 0;
    std::size_t strings = 0;
  };
  using LoopStack = std::vector<DirtySet>;

  static bool is_loop(JK kind) {
    return kind == JK::While || kind == JK::Repeat || kind == JK::NumericFor || kind == JK::GenericFor;
  }

  // flow.js foldStatement's enter/leave around one node. `slot` is the parent slot (null for the
  // statement itself, which is never replaced). `target` marks assignment targets, `call_statement`
  // a call that stands alone, `expands` a value in a last position that can expand to many values.
  void fold_at(JN& node, js::NP* slot, bool target, bool call_statement, bool expands,
               FoldCount& count, LoopStack& outer) {
    const JK kind = node.kind;
    if (kind == JK::Function) depth += 1;
    const bool loop = is_loop(kind);
    if (loop) {
      outer.push_back(dirty);
      DirtySet found = loop_dirty(node);
      if (!found->empty()) {
        if (dirty) {
          std::set<const void*> merged = *dirty;
          merged.insert(found->begin(), found->end());
          dirty = merged;
        } else {
          dirty = *found;
        }
      }
    }
    bool replaced = false;
    if (slot && !target && !call_statement && (kind == JK::Call || kind == JK::Index) &&
        is_foldable(node)) {
      js::NP value = fold_expression(node, expands);
      if (value) {
        count.folded += 1;
        if (value->kind == JK::String) count.strings += 1;
        replace_slot(*slot, std::move(value));
        replaced = true;
      }
    }
    if (!replaced) fold_children(node, count, outer);
    if (kind == JK::Function) depth -= 1;
    if (loop) {
      dirty = outer.back();
      outer.pop_back();
    }
  }

  // Visits the child slots of a node with the context flow.js derives from the edge.
  void fold_children(JN& node, FoldCount& count, LoopStack& outer) {
    auto visit = [&](js::NP& child, bool target, bool call_statement, bool expands) {
      if (child) fold_at(*child, &child, target, call_statement, expands, count, outer);
    };
    switch (node.kind) {
      case JK::Assignment:
        for (std::size_t i = 0; i < node.list.size(); ++i) {
          visit(node.list[i], true, false, false);
        }
        for (std::size_t i = 0; i < node.list2.size(); ++i) {
          visit(node.list2[i], false, false, i + 1 == node.list2.size());
        }
        return;
      case JK::FunctionDeclaration:
        visit(node.a, true, false, false);
        visit(node.b, false, false, false);
        return;
      case JK::CallStatement:
        visit(node.a, false, true, false);
        return;
      case JK::Table:
        for (std::size_t i = 0; i < node.list.size(); ++i) {
          js::JN& entry = *node.list[i];
          const bool last = i + 1 == node.list.size();
          if (!entry.ekey) {
            visit(entry.b, false, false, last);
          } else {
            visit(entry.a, false, false, false);
            visit(entry.b, false, false, false);
          }
        }
        return;
      default:
        for_each_child(node, [&](js::NP& child) {
          const bool in_list = !node.list.empty() && &child >= node.list.data() &&
                               &child < node.list.data() + node.list.size();
          const bool last = in_list && &child == &node.list.back();
          visit(child, false, false, last);
        });
        return;
    }
  }

  // Replaces a node by its value. The old subtree is kept alive: the bindings still list its Name
  // nodes as reads (flow.js keeps them too), and the prelude removal compares those nodes by address.
  void replace_slot(js::NP& slot, js::NP value) {
    replaced_nodes.push_back(std::move(slot));
    slot = std::move(value);
  }

  // flow.js foldStatement(evaluator, statement): folds the Call and Index nodes of one statement.
  FoldCounts fold_statement(JN& statement) {
    FoldCount count;
    LoopStack outer;
    fold_at(statement, nullptr, false, false, false, count, outer);
    return {count.folded, count.strings};
  }

  // flow.js ba(evaluator, chunk): replaces every index into a cached table, outside assignment targets.
  FoldCounts fold_indexes(JN& chunk) {
    FoldCounts out;
    if (caches.empty()) return out;
    std::set<const JN*> targets;
    std::function<void(JN&)> collect = [&](JN& node) {
      if (node.kind == JK::Assignment) {
        for (const auto& target : node.list) targets.insert(target.get());
      } else if (node.kind == JK::FunctionDeclaration && node.a) {
        targets.insert(node.a.get());
      }
      for_each_child(node, [&](js::NP& child) {
        if (child) collect(*child);
      });
    };
    collect(chunk);
    auto replace = [&](js::NP& slot) {
      if (targets.count(slot.get())) return;
      js::NP value = fold_index(*slot);
      if (!value) return;
      out.folded += 1;
      if (value->kind == JK::String) out.strings += 1;
      replace_slot(slot, std::move(value));
    };
    for_each_child(chunk, [&](js::NP& child) {
      if (child) js::transform(child, replace);
    });
    return out;
  }

  // ----- 6. the 03-str prelude removal (flow.js ai, with ac, ad, ae, af, ag and ah) -----------

  // A need is a binding (the first member set) or an object (a table or a cell, the second).
  using Need = std::pair<const Binding*, const void*>;
  using Needs = std::set<Need>;
  using Owners = std::map<const JN*, const JN*>;  // node -> top-level statement that holds it

  // flow.js ac(statement, owner, writes, copies): the bindings a statement needs to run, or none
  // when it is impure (a global is written or read, or it declares a function).
  std::optional<Needs> statement_needs(JN& statement, Owners& owner, js::Writes& writes,
                                       const std::map<const Binding*, const Binding*>& copy_map) {
    bool impure = false;
    Needs out;
    auto add = [&](const Binding* binding) {
      if (!binding) return;
      if (binding->kind == Binding::Kind::Global) {
        impure = true;
        return;
      }
      out.insert({binding, nullptr});
      auto copy = copy_map.find(binding);
      if (copy != copy_map.end() && copy->second) out.insert({copy->second, nullptr});
    };
    std::function<void(JN&)> index = [&](JN& node) {
      owner[&node] = &statement;
      if (node.kind == JK::FunctionDeclaration) impure = true;
      for_each_child(node, [&](js::NP& child) {
        if (child) index(*child);
      });
    };
    index(statement);
    const BindingSet written = js::collect_writes(statement, true, &copy_map, nullptr);
    for (const Binding* binding : written) add(binding);
    const BindingSet reads = js::collect_reads(statement);
    for (const Binding* binding : writes.writes_of_node(statement, reads)) add(binding);
    // flow.js `p(b) && i(b)`: a global that is only read does not make the statement impure.
    for (const Binding* binding : reads) {
      if (binding && binding->kind != Binding::Kind::Global) add(binding);
    }
    if (impure) return std::nullopt;
    return out;
  }

  // flow.js ad(entry, candidates, owner): a binding that a read outside the candidate statements uses.
  static bool read_outside(const Need& need, const std::set<const JN*>& candidates, const Owners& owner) {
    if (!need.first) return false;
    for (const JN* read : need.first->reads) {
      auto found = owner.find(read);
      const JN* holder = found == owner.end() ? nullptr : found->second;
      if (!holder || !candidates.count(holder)) return true;
    }
    return false;
  }

  // flow.js ae(evaluator, candidates, owner): the tables reachable from the globals and from the
  // values of bindings that a statement outside the candidates still reads.
  std::set<const runtime::Table*> reachable_tables(const std::set<const JN*>& candidates, const Owners& owner) {
    std::vector<V> pending;
    if (runtime::Table* globals = rt.globals_table()) pending.push_back(V(globals));
    for (const auto& [binding, value] : values) {
      if (read_outside({binding, nullptr}, candidates, owner)) pending.push_back(value);
    }
    std::set<const runtime::Table*> seen;
    while (!pending.empty()) {
      const V value = pending.back();
      pending.pop_back();
      const auto* table = std::get_if<runtime::Table*>(&value);
      if (!table || !*table || seen.count(*table)) continue;
      seen.insert(*table);
      for (const auto& [key, item] : (*table)->entries) {
        pending.push_back(key);
        pending.push_back(item);
      }
      if ((*table)->metatable) pending.push_back(V((*table)->metatable));
    }
    return seen;
  }

  // flow.js af(mutated, reachable, cell_binding, candidates, owner): a mutation that outside code sees.
  bool mutation_visible(const std::set<runtime::Object*>& mutated_objects,
                        const std::set<const runtime::Table*>& reachable,
                        const std::map<const runtime::Object*, const Binding*>& cell_binding,
                        const std::set<const JN*>& candidates, const Owners& owner) {
    for (const runtime::Object* object : mutated_objects) {
      if (dynamic_cast<const runtime::Table*>(object)) {
        if (reachable.count(static_cast<const runtime::Table*>(object))) return true;
        continue;
      }
      auto found = cell_binding.find(object);
      if (found == cell_binding.end() || read_outside({found->second, nullptr}, candidates, owner)) return true;
    }
    return false;
  }

  // flow.js ag: drops candidates whose needs a statement outside the candidates still reads.
  static void drop_unneeded(std::set<const JN*>& candidates, const std::map<const JN*, Needs>& needs,
                            const Owners& owner) {
    for (std::size_t round = 0; round < needs.size() && !candidates.empty(); ++round) {
      bool dropped = false;
      for (auto it = candidates.begin(); it != candidates.end();) {
        bool live = false;
        for (const Need& need : needs.at(*it)) {
          if (read_outside(need, candidates, owner)) {
            live = true;
            break;
          }
        }
        if (live) {
          it = candidates.erase(it);
          dropped = true;
        } else {
          ++it;
        }
      }
      if (!dropped) break;
    }
  }

  // flow.js ah: drops candidates whose mutations are visible to code that stays.
  void drop_visible_mutators(std::set<const JN*>& candidates, const std::map<const JN*, Needs>& needs,
                             const Owners& owner) {
    if (mutated.empty()) return;
    std::map<const runtime::Object*, const Binding*> cell_binding;
    for (const auto& [binding, cell] : cells) cell_binding[cell] = binding;
    for (std::size_t round = 0; round < needs.size() && !candidates.empty(); ++round) {
      const auto reachable = reachable_tables(candidates, owner);
      bool dropped = false;
      for (auto it = candidates.begin(); it != candidates.end();) {
        auto older = mutated.find(*it);
        if (older != mutated.end() &&
            mutation_visible(older->second, reachable, cell_binding, candidates, owner)) {
          it = candidates.erase(it);
          dropped = true;
        } else {
          ++it;
        }
      }
      if (!dropped) break;
      drop_unneeded(candidates, needs, owner);
    }
  }

  // flow.js ai(evaluator, chunk): removes the decoder statements that only build values nobody else
  // needs. Returns the number of statements removed.
  std::size_t remove_prelude(JN& chunk) {
    if (be.empty()) return 0;
    // flow.js builds the copy analysis from the chunk as it is now, after the folds.
    const copychains::SingleAssignments single_now = copychains::single_assignments(chunk);
    std::map<const Binding*, const Binding*> copy_map;
    for (const auto& [binding, source] : copychains::copy_targets(single_now)) copy_map[binding] = source;
    js::Writes writes(chunk, &copy_map);
    Owners owner;
    std::map<const JN*, Needs> needs;
    for (const JN* statement : be) {
      // ac reads the statement only; the walk needs a mutable reference for the Writes API.
      auto found = statement_needs(const_cast<JN&>(*statement), owner, writes, copy_map);
      if (found) needs[statement] = std::move(*found);
    }
    std::set<const JN*> candidates;
    for (const auto& [statement, unused] : needs) candidates.insert(statement);
    drop_unneeded(candidates, needs, owner);
    drop_visible_mutators(candidates, needs, owner);
    if (candidates.empty()) return 0;
    auto& statements = chunk.list;
    const std::size_t before = statements.size();
    for (auto& statement : statements) {
      if (candidates.count(statement.get())) removed_statements.push_back(std::move(statement));
    }
    statements.erase(std::remove_if(statements.begin(), statements.end(),
                                    [](const js::NP& statement) { return !statement; }),
                     statements.end());
    return before - statements.size();
  }

  // flow.js distrust(written): taints the bindings of written cells and the values of written tables.
  void distrust(const std::set<runtime::Object*>& written) {
    std::map<const runtime::Cell*, const Binding*> by_cell;
    for (const auto& [binding, cell] : cells) by_cell[cell] = binding;
    for (runtime::Object* object : written) {
      auto found = by_cell.find(dynamic_cast<const runtime::Cell*>(object));
      if (found != by_cell.end() && found->second) tainted_set.insert(found->second);
    }
    for (const auto& [binding, value] : values) {
      const void* id = identity(value);
      auto* table = std::get_if<runtime::Table*>(&value);
      if (table && written.count(*table) && !caches.count(*table)) unfoldable_set.insert(binding);
      (void)id;
    }
  }

  // flow.js Br(calls): runs each call with evaluated arguments (up to 2e4) and records its writes.
  std::size_t run_calls(const std::vector<const JN*>& calls) {
    depth = 0;
    me = nullptr;
    dirty.reset();
    std::size_t count = 0;
    std::set<runtime::Object*> written;
    for (const JN* call : calls) {
      if (count >= 20000) break;
      bool arguments_ok = true;
      for (const js::NP& arg : call->list) {
        if (!(is_literal_node(arg.get()) || arg->kind == JK::Name)) {
          arguments_ok = false;
          break;
        }
      }
      if (!arguments_ok) continue;
      std::optional<V> fn = callable_closure(call->a.get());
      if (!fn || writes_function(*fn)) continue;
      count += 1;
      Eval outcome;
      runtime::Frame frame = runtime::record([&] {
        Values args;
        bool all = true;
        for (const js::NP& arg : call->list) {
          Eval item = evaluate_copies(arg.get());
          if (!item.ok) {
            all = false;
            break;
          }
          args.push_back(item.value);
        }
        outcome = all ? call_value(*fn, args) : Eval{};
      });
      for (runtime::Object* object : frame.writes) {
        written.insert(object);
        if (auto* table = dynamic_cast<runtime::Table*>(object)) {
          if (outcome.ok) caches.insert(table);
        }
      }
    }
    distrust(written);
    return count;
  }

  // ----- 3. statements ------------------------------------------------------------------------

  // flow.js prepare.
  void prepare(const std::function<void(JN&, std::size_t)>& callback) {
    const std::vector<js::NP>& statements = chunk.list;
    std::vector<BindingSet> writes = writes_by_statement(statements);
    live = callback != nullptr;
    for (std::size_t index = 0; index < statements.size(); ++index) {
      JN& statement = *statements[index];
      point = index;
      if (callback) {
        depth = 0;
        dirty.reset();
        me = &writes[index];
        for (const Binding* binding : touched(statement)) {
          const_cast<BindingSet*>(me)->insert(binding);
        }
        callback(statement, index);
      }
      if (statement.kind == JK::Return) break;
      if (!runnable(statement)) {
        skipped_statements.push_back(&statement);
        taint_statement(statement);
        continue;
      }
      try {
        const std::size_t swallows_before = static_cast<std::size_t>(rt.swallows());
        evaluator::Machine::Outcome outcome;
        runtime::Frame frame = runtime::witness([&] { outcome = rt.exec_root(statement); });
        if (static_cast<std::size_t>(rt.swallows()) != swallows_before) {
          skipped_statements.push_back(&statement);
          taint_statement(statement);
          continue;
        }
        be.insert(&statement);
        if (!frame.older.empty()) mutated[&statement] = frame.older;
        record_declarations(statement);
        track_statement(statement);
        if (outcome.flow != "none") break;
      } catch (...) {
        skipped_statements.push_back(&statement);
        be.erase(&statement);
        failures += 1;
        taint_statement(statement);
        continue;
      }
    }
    live = false;
    collect_values();
    const std::vector<const JN*> calls = index_uses();
    run_calls(calls);
  }

  std::map<const JN*, std::set<runtime::Object*>> mutated;
  // Statements removed by the prelude pass, kept alive: bindings and the reads still point at them.
  std::vector<js::NP> removed_statements;
  std::vector<js::NP> replaced_nodes;  // subtrees replaced by folds, kept alive as above
};

Evaluator::Evaluator(JN& chunk, long step_limit) : impl_(std::make_unique<Impl>(chunk, step_limit)) {
  Impl& impl = *impl_;
  // flow.js constructor: the copy analysis, the summary of every function, and the sandbox.
  impl.single = copychains::single_assignments(chunk);
  for (const auto& [binding, source] : copychains::copy_targets(impl.single)) {
    impl.copies[binding] = source;
  }
  impl.summary = std::make_unique<js::Writes>(chunk, &impl.copies);
  if (runtime::Table* table = impl.rt.globals_table()) {
    if (const V value = table->get(V(std::string("table"))); std::holds_alternative<runtime::Table*>(value)) {
      for (const char* name : {"insert", "remove", "sort"}) {
        const V fn = std::get<runtime::Table*>(value)->get(V(std::string(name)));
        if (!is_nil(fn)) impl.impure.insert(identity(fn));
      }
    }
    for (const char* name : {"rawset", "setmetatable", "collectgarbage"}) {
      const V fn = table->get(V(std::string(name)));
      if (!is_nil(fn)) impl.impure.insert(identity(fn));
    }
  }
  impl.rt.install_sandbox();
}

Evaluator::~Evaluator() = default;

Evaluator::FoldCounts Evaluator::fold_statement(js::JN& statement) {
  auto counts = impl_->fold_statement(statement);
  return {counts.folded, counts.strings};
}

Evaluator::FoldCounts Evaluator::fold_indexes(js::JN& chunk) {
  auto counts = impl_->fold_indexes(chunk);
  return {counts.folded, counts.strings};
}

Evaluator& Evaluator::prepare(const std::function<void(js::JN&, std::size_t)>& callback) {
  impl_->prepare(callback);
  return *this;
}

js::NP Evaluator::fold(const js::JN& node, bool single) { return impl_->fold_expression(node, single); }

std::size_t Evaluator::remove_prelude(js::JN& chunk) { return impl_->remove_prelude(chunk); }

const std::vector<const js::JN*>& Evaluator::skipped() const { return impl_->skipped_statements; }
std::size_t Evaluator::failure_count() const { return impl_->failures; }
const std::vector<Evaluator::Declaration>& Evaluator::declarations() const { return impl_->declarations; }
const std::map<const js::Binding*, runtime::Value>& Evaluator::values() const { return impl_->values; }
const std::set<const js::Binding*>& Evaluator::unfoldable() const { return impl_->unfoldable_set; }
const std::set<const js::Binding*>& Evaluator::tainted() const { return impl_->tainted_set; }
std::size_t Evaluator::cache_count() const { return impl_->caches.size(); }
evaluator::Machine& Evaluator::machine() { return impl_->rt; }

}  // namespace decoder
}  // namespace prometheus
