#include "newvm.hpp"

#include "builders.hpp"
#include "js_number.hpp"

#include <cmath>
#include <cstdlib>
#include <map>
#include <memory>
#include <regex>
#include <set>
#include <unordered_map>

namespace prometheus {
namespace newvm {
namespace {

using js::JN;
using js::JK;
using js::NP;
using js::S;

// ------------------------------------------------------------------ value model
// src/newvm.js `c`/`d`/`e`/`f`/`g`: the probe's table values with JavaScript semantics
// (typeof keys, insertion-ordered Map entries, sparse arrays).

struct Table;
struct Value;

struct Value {
  enum class K { Undefined, Nil, Bool, Num, Str, Tab };
  K kind = K::Undefined;
  bool b = false;
  double n = 0;
  S s;
  std::shared_ptr<Table> t;

  static Value undefined() { return Value{}; }
  static Value nil() { Value v; v.kind = K::Nil; return v; }
  static Value boolean(bool b) { Value v; v.kind = K::Bool; v.b = b; return v; }
  static Value number(double n) { Value v; v.kind = K::Num; v.n = n; return v; }
  static Value string(S s) { Value v; v.kind = K::Str; v.s = std::move(s); return v; }
  static Value table(std::shared_ptr<Table> t) { Value v; v.kind = K::Tab; v.t = std::move(t); return v; }
};

struct Table {
  std::vector<std::pair<S, Value>> values;             // Map entries in insertion order
  std::vector<std::optional<Value>> array;             // sparse array (nullopt = hole)
};

// flow.js d(): the `typeof:value` Map key.
S type_key(const Value& v) {
  switch (v.kind) {
    case Value::K::Undefined: return u"undefined:undefined";
    case Value::K::Nil: return u"object:null";
    case Value::K::Bool: return v.b ? u"boolean:true" : u"boolean:false";
    case Value::K::Num: {
      if (v.n == 0 && std::signbit(v.n)) return u"number:-0";
      return u"number:" + S(js_number::number_text(v.n).begin(), js_number::number_text(v.n).end());
    }
    case Value::K::Str: return u"string:" + v.s;
    case Value::K::Tab: return u"table:[object Object]";
  }
  return u"undefined:undefined";
}

// flow.js e(): Map get (missing reads as undefined).
Value table_get(const std::shared_ptr<Table>& table, const Value& key) {
  if (!table) return Value::undefined();
  const S k = type_key(key);
  for (const auto& entry : table->values) {
    if (entry.first == k) return entry.second;
  }
  return Value::undefined();
}

Value table_get_raw(const std::shared_ptr<Table>& table, const S& key) {
  if (!table) return Value::undefined();
  for (const auto& entry : table->values) {
    if (entry.first == key) return entry.second;
  }
  return Value::undefined();
}

// flow.js f(): Map set; positive integer keys also index the array part.
void table_set(const std::shared_ptr<Table>& table, const Value& key, const Value& value) {
  if (!table) return;
  const S k = type_key(key);
  for (auto& entry : table->values) {
    if (entry.first == k) {
      entry.second = value;
      break;
    }
  }
  const bool fresh = [&] {
    for (const auto& entry : table->values) {
      if (entry.first == k) return false;
    }
    return true;
  }();
  if (fresh) table->values.emplace_back(k, value);
  if (key.kind == Value::K::Num) {
    const double index = key.n;
    if (std::isfinite(index) && index == std::floor(index) && index > 0) {
      const std::size_t slot = static_cast<std::size_t>(index) - 1;
      if (slot >= table->array.size()) table->array.resize(slot + 1);
      table->array[slot] = value;
    }
  }
}

// flow.js g(): the present (non-hole) array values.
std::vector<Value> array_values(const std::shared_ptr<Table>& table) {
  std::vector<Value> out;
  if (!table) return out;
  for (const auto& slot : table->array) {
    if (slot) out.push_back(*slot);
  }
  return out;
}

// flow.js h(): strips Paren wrappers (builders.hpp provides js::unparen).
using js::unparen;

// JavaScript Number(): ToNumber over the probe's value model.
double to_number(const Value& v) {
  switch (v.kind) {
    case Value::K::Undefined: return std::nan("");
    case Value::K::Nil: return 0;
    case Value::K::Bool: return v.b ? 1 : 0;
    case Value::K::Num: return v.n;
    case Value::K::Tab: return std::nan("");
    case Value::K::Str: {
      const std::string text = [&] {
        std::string out;
        for (char16_t unit : v.s) out.push_back(static_cast<char>(unit & 0xFF));
        return out;
      }();
      const char* begin = text.c_str();
      char* end = nullptr;
      const double parsed = std::strtod(begin, &end);
      if (end == begin) return std::nan("");
      while (*end == ' ' || *end == '\t' || *end == '\n' || *end == '\r' || *end == '\v' ||
             *end == '\f') {
        ++end;
      }
      if (*end != '\0') return std::nan("");
      const std::string head = text.substr(0, static_cast<std::size_t>(end - begin));
      if (head == "inf" || head == "Inf" || head == "+inf" || head == "-inf") return std::nan("");
      return parsed;
    }
  }
  return std::nan("");
}

// flow.js m(): number-or-undefined. Numbers pass through; strings must be a plain
// decimal or 0x-hex literal; every other type (nil, boolean, table, ...) is undefined.
bool arith_number(const Value& v, double& out) {
  if (v.kind == Value::K::Num) { out = v.n; return true; }
  if (v.kind != Value::K::Str) return false;
  std::string text;
  for (char16_t unit : v.s) text.push_back(static_cast<char>(unit & 0xFF));
  static const std::regex decimal(R"(^[-+]?(\d+\.?\d*|\.\d+)([eE][-+]?\d+)?$)");
  std::size_t start = (!text.empty() && (text[0] == '-' || text[0] == '+')) ? 1 : 0;
  if (text.size() >= start + 2 && text[start] == '0' && (text[start + 1] == 'x' || text[start + 1] == 'X')) {
    const std::string digits = text.substr(start + 2);
    if (digits.empty() || digits.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return false;
    const double value = static_cast<double>(std::stoull(digits, nullptr, 16));
    out = (text[0] == '-') ? -value : value;
    return true;
  }
  if (!std::regex_match(text, decimal)) return false;
  out = std::strtod(text.c_str(), nullptr);
  return !std::isnan(out);
}

// JavaScript truthiness.
bool truthy(const Value& v) {
  switch (v.kind) {
    case Value::K::Undefined:
    case Value::K::Nil: return false;
    case Value::K::Bool: return v.b;
    case Value::K::Num: return v.n != 0 && !std::isnan(v.n);
    case Value::K::Str: return !v.s.empty();
    case Value::K::Tab: return true;
  }
  return false;
}

// flow.js ad(): Lua literal text for a value (via JavaScript String semantics).
S quote_string(const S& text) {
  S out = u"\"";
  for (char16_t unit : text) {
    if (unit == u'\\') out += u"\\\\";
    else if (unit == u'"') out += u"\\\"";
    else if (unit == u'\r') out += u"\\r";
    else if (unit == u'\n') out += u"\\n";
    else if (unit == u'\t') out += u"\\t";
    else if (unit == 0) out += u"\\0";
    else out.push_back(unit);
  }
  out += u"\"";
  return out;
}

S number_text_js(double n) {
  if (std::isnan(n)) return u"0/0";
  if (n == std::numeric_limits<double>::infinity()) return u"math.huge";
  if (n == -std::numeric_limits<double>::infinity()) return u"-math.huge";
  if (n == 0 && std::signbit(n)) return u"-0";
  const std::string text = js_number::number_text(n);
  return S(text.begin(), text.end());
}

S js_string(const Value& v) {
  switch (v.kind) {
    case Value::K::Undefined: return u"undefined";
    case Value::K::Nil: return u"null";
    case Value::K::Bool: return v.b ? u"true" : u"false";
    case Value::K::Num: {
      if (std::isnan(v.n)) return u"NaN";
      if (v.n == std::numeric_limits<double>::infinity()) return u"Infinity";
      if (v.n == -std::numeric_limits<double>::infinity()) return u"-Infinity";
      if (v.n == 0 && std::signbit(v.n)) return u"-0";
      const std::string text = js_number::number_text(v.n);
      return S(text.begin(), text.end());
    }
    case Value::K::Str: return v.s;
    case Value::K::Tab: return u"[object Object]";
  }
  return u"undefined";
}

S literal_text(const Value& v) {
  switch (v.kind) {
    case Value::K::Undefined:
    case Value::K::Nil: return u"nil";
    case Value::K::Bool: return v.b ? u"true" : u"false";
    case Value::K::Str: return quote_string(v.s);
    case Value::K::Num: return number_text_js(v.n);
    case Value::K::Tab: return u"nil";
  }
  return u"nil";
}

// flow.js ae/af: identifier test and the `_ENV[...]` fallback.
bool is_identifier(const S& name) {
  if (name.empty()) return false;
  const auto letter = [](char16_t c) {
    return (c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z') || c == u'_';
  };
  const auto digit = [](char16_t c) { return c >= u'0' && c <= u'9'; };
  if (!letter(name[0])) return false;
  for (std::size_t i = 1; i < name.size(); ++i) {
    if (!letter(name[i]) && !digit(name[i])) return false;
  }
  static const std::set<S> keywords = {
      u"and",   u"break", u"do",     u"else",  u"elseif", u"end",   u"false", u"for",
      u"function", u"goto", u"if",    u"in",    u"local",  u"nil",   u"not",   u"or",
      u"repeat", u"return", u"then",  u"true",  u"until",  u"while"};
  return !keywords.count(name);
}

S global_access(const Value& v) {
  if (v.kind == Value::K::Str && is_identifier(v.s)) return v.s;
  return u"_ENV[" + literal_text(v) + u"]";
}

// ------------------------------------------------------------------ AST helpers
struct EvalResult {
  bool ok = false;
  Value value;
};
EvalResult eval_constant(const JN* raw, const std::map<S, Value>& env);

// flow.js j(): walk with enter-prune (a false return skips the children).
template <class F>
bool walk_prune(JN& node, F&& enter) {
  if (!enter(node)) return false;
  bool keep = true;
  js::for_each_child(node, [&](NP& child) {
    if (!keep || !child) return;
    if (!walk_prune(*child, enter)) keep = false;
  });
  return keep;
}

// The synthetic `{kind:"Block", statements}` walks in flow.js only iterate a statement list.
template <class F>
void walk_list(const std::vector<NP>& statements, F&& enter) {
  for (const auto& statement : statements) {
    if (!statement) continue;
    if (!walk_prune(*statement, enter)) return;
  }
}

// flow.js k(): a plain Name node equal to `name`.
bool is_name(const JN* node, const S& name) {
  const JN* flat = unparen(node);
  return flat && flat->kind == JK::Name && flat->str == name;
}

// flow.js m(): the numeric literal of an index expression (undefined when not a number).
std::optional<double> number_index(const JN* node) {
  const JN* flat = unparen(node);
  if (flat && flat->kind == JK::Number) return flat->num;
  return std::nullopt;
}

// flow.js v(): `base[index]` with optional name checks on both sides.
bool index_on(const JN* node, const S& base, const std::optional<S>& index = std::nullopt) {
  const JN* flat = unparen(node);
  if (!flat || flat->kind != JK::Index) return false;
  if (!is_name(flat->a.get(), base)) return false;
  return !index || is_name(flat->b.get(), *index);
}

// flow.js w(): a one-target, one-value Assignment matching both predicates.
template <class T, class E>
bool assign_pair(const JN* node, T&& target_ok, E&& expr_ok) {
  if (!node || node->kind != JK::Assignment) return false;
  if (node->list.size() != 1 || node->list2.size() != 1) return false;
  return target_ok(*node->list[0]) && expr_ok(*node->list2[0]);
}

// flow.js x`: some statement is an Assignment whose target matches.
template <class P>
bool some_assign(const std::vector<JN*>& statements, P&& pred) {
  for (JN* statement : statements) {
    if (!statement || statement->kind != JK::Assignment) continue;
    if (statement->list.size() != 1) continue;
    if (pred(*statement->list[0])) return true;
  }
  return false;
}

// ------------------------------------------------------------------ probe (n)
// flow.js n(): find the five-parameter dispatcher function.
struct VmLayout {
  JN* function = nullptr;
  std::vector<S> params;
  S programcounter;
  S opcode;
  S instruction;
  std::vector<S> operands;
  std::vector<std::optional<double>> operandslots;
  std::optional<double> codekey;
  std::optional<double> constantskey;
  JN* whilenode = nullptr;
};

std::optional<VmLayout> find_dispatcher(JN& root) {
  JN* found = nullptr;
  walk_prune(root, [&](JN& node) {
    if (found) return false;
    if (node.kind != JK::Function || node.names.size() != 5) return true;
    const std::vector<NP>* statements =
        (node.a && node.a->kind == JK::Block) ? &node.a->list : nullptr;
    if (!statements) return true;
    bool has_while = false;
    for (const auto& statement : *statements) {
      if (statement && statement->kind == JK::While) has_while = true;
    }
    if (!has_while) return true;
    const JN* first = statements->empty() ? nullptr : (*statements)[0].get();
    if (!first || first->kind != JK::LocalDeclaration || first->list.size() < 2) return true;
    const JN* left = unparen(first->list[0].get());
    const JN* right = unparen(first->list[1].get());
    if (!left || !right || left->kind != JK::Index || right->kind != JK::Index) return true;
    if (!is_name(left->a.get(), node.names[0]) || !is_name(right->a.get(), node.names[0])) {
      return true;
    }
    found = &node;
    return false;
  });
  if (!found) return std::nullopt;
  const std::vector<NP>& statements = found->a->list;
  const JN* first = statements[0].get();
  VmLayout out;
  out.function = found;
  out.params = found->names;
  out.codekey = number_index(first->list[0]->b.get());
  out.constantskey = number_index(first->list[1]->b.get());
  JN* loop = nullptr;
  for (const auto& statement : statements) {
    if (statement && statement->kind == JK::While) {
      loop = statement.get();
      break;
    }
  }
  if (!loop) return std::nullopt;
  const std::vector<NP>& body = loop->b->list;
  if (body.size() < 4) return std::nullopt;
  const JN* load = body[0].get();
  const JN* pc_assign = body[1] && body[1]->kind == JK::Assignment && !body[1]->list.empty()
                            ? body[1]->list[0].get()
                            : nullptr;
  const JN* op_assign = body[2] && body[2]->kind == JK::Assignment && !body[2]->list.empty()
                            ? body[2]->list[0].get()
                            : nullptr;
  const JN* operands_assign = body[3].get();
  if (!load || load->kind != JK::Assignment || load->list.empty() || !pc_assign ||
      pc_assign->kind != JK::Name || !op_assign || op_assign->kind != JK::Name ||
      !operands_assign || operands_assign->kind != JK::Assignment ||
      operands_assign->list.size() != 4) {
    return std::nullopt;
  }
  out.instruction = load->list[0]->str;
  out.programcounter = pc_assign->str;
  out.opcode = op_assign->str;
  for (const auto& target : operands_assign->list) {
    if (!target || target->kind != JK::Name) return std::nullopt;
    out.operands.push_back(target->str);
  }
  for (const auto& expression : operands_assign->list2) {
    const auto slot = number_index(expression ? expression->b.get() : nullptr);
    if (!slot) return std::nullopt;
    out.operandslots.push_back(slot);
  }
  out.whilenode = loop;
  return out;
}

// ------------------------------------------------------------------ shards (o/p)
struct ShardsCall {
  JN* node = nullptr;
  std::shared_ptr<Table> shards;
  double count = 0;
  double root = 0;
};

std::optional<ShardsCall> find_shards(JN& root) {
  std::optional<ShardsCall> found;
  walk_prune(root, [&](JN& node) {
    if (found) return false;
    if (node.kind != JK::Call || node.list.size() < 3) return true;
    const JN* table_arg = node.list[0].get();
    if (!table_arg || table_arg->kind != JK::Table) return true;
    const Value count = eval_constant(node.list[1].get(), {}).value;
    const Value root_value = eval_constant(node.list[2].get(), {}).value;
    if (count.kind != Value::K::Num || !std::isfinite(count.n)) return true;
    if (root_value.kind != Value::K::Num || !std::isfinite(root_value.n)) return true;
    const EvalResult table_eval = eval_constant(node.list[0].get(), {});
    if (!table_eval.ok) return true;
    const Value& table = table_eval.value;
    if (table.kind != Value::K::Tab || !table.t || table.t->array.empty()) return true;
    bool shape_ok = true;
    for (const auto& shard_slot : array_values(table.t)) {
      if (shard_slot.kind != Value::K::Tab || !shard_slot.t) {
        shape_ok = false;
        break;
      }
      if (shard_slot.t->array.size() < 3) {
        // entries must each be a table with at least three slots
      }
      for (const auto& entry_slot : array_values(shard_slot.t)) {
        if (entry_slot.kind != Value::K::Tab || !entry_slot.t || entry_slot.t->array.size() < 3) {
          shape_ok = false;
          break;
        }
      }
      if (!shape_ok) break;
    }
    if (!shape_ok) return true;
    found = ShardsCall{&node, table.t, count.n, root_value.n};
    return false;
  });
  return found;
}

// flow.js p(): materialize the per-shard tables (b[0] stays null, b[1..count] hold tables).
struct ShardArray {
  std::vector<std::shared_ptr<Table>> slots;  // 0-based mirror of JS b: slots[0] == null
};

std::shared_ptr<Table> build_shards(const ShardsCall& call) {
  ShardArray b;
  b.slots.push_back(nullptr);
  for (std::size_t d = 1; d <= static_cast<std::size_t>(call.count); ++d) {
    b.slots.push_back(std::make_shared<Table>());
  }
  for (const auto& shard_slot : array_values(call.shards)) {
    if (shard_slot.kind != Value::K::Tab || !shard_slot.t) return nullptr;
    for (const auto& entry_slot : array_values(shard_slot.t)) {
      if (entry_slot.kind != Value::K::Tab || !entry_slot.t) return nullptr;
      const Value key = table_get(entry_slot.t, Value::number(1));
      const Value slot = table_get(entry_slot.t, Value::number(2));
      Value value = table_get(entry_slot.t, Value::number(3));
      if (truthy(table_get(entry_slot.t, Value::number(4)))) {
        // `g = b[g]`: the slot-3 number re-enters the shard array.
        if (value.kind == Value::K::Num && !std::isnan(value.n)) {
          const double index = value.n;
          const std::size_t at = static_cast<std::size_t>(index);
          if (index != std::floor(index) || at >= b.slots.size() || !b.slots[at]) {
            value = Value::undefined();
          } else {
            value = Value::table(b.slots[at]);
          }
        } else {
          value = Value::undefined();
        }
      }
      if (key.kind != Value::K::Num || std::isnan(key.n)) return nullptr;
      const double index = key.n;
      const std::size_t at = static_cast<std::size_t>(index);
      if (index != std::floor(index) || at == 0 || at >= b.slots.size() || !b.slots[at]) {
        return nullptr;
      }
      table_set(b.slots[at], slot, value);
    }
  }
  if (std::isnan(call.root)) return nullptr;
  const double root_index = call.root;
  const std::size_t at = static_cast<std::size_t>(root_index);
  if (root_index != std::floor(root_index) || at >= b.slots.size()) return nullptr;
  return b.slots[at];  // b[root] || null
}

// ------------------------------------------------------------------ constant evaluation
// flow.js i(): the constant evaluator over literal syntax only.
EvalResult eval_constant(const JN* raw, const std::map<S, Value>& env);

EvalResult eval_fail() { return EvalResult{false, Value::undefined()}; }

EvalResult eval_ok(Value v) { return EvalResult{true, std::move(v)}; }

EvalResult eval_constant(const JN* raw, const std::map<S, Value>& env) {
  const JN* node = unparen(raw);
  if (!node) return eval_fail();
  switch (node->kind) {
    case JK::Nil: return eval_ok(Value::nil());
    case JK::True: return eval_ok(Value::boolean(true));
    case JK::False: return eval_ok(Value::boolean(false));
    case JK::Number: return eval_ok(Value::number(node->num));
    case JK::String: return eval_ok(Value::string(node->str));
    case JK::Name: {
      const auto found = env.find(node->str);
      if (found == env.end()) return eval_fail();
      return eval_ok(found->second);
    }
    case JK::Unary: {
      const EvalResult inner = eval_constant(node->a.get(), env);
      if (!inner.ok) return eval_fail();
      if (node->str == u"-") return eval_ok(Value::number(-to_number(inner.value)));
      if (node->str == u"+") return eval_ok(Value::number(to_number(inner.value)));
      if (node->str == u"not") return eval_ok(Value::boolean(!truthy(inner.value)));
      if (node->str == u"#") {
        if (truthy(inner.value) && inner.value.kind == Value::K::Tab && inner.value.t) {
          return eval_ok(Value::number(static_cast<double>(inner.value.t->array.size())));
        }
        return eval_fail();
      }
      return eval_fail();
    }
    case JK::Binary: {
      const EvalResult left = eval_constant(node->a.get(), env);
      if (!left.ok) return eval_fail();
      const EvalResult right = eval_constant(node->b.get(), env);
      if (!right.ok) return eval_fail();
      const Value& f = left.value;
      const Value& g = right.value;
      const S& op = node->str;
      try {
        if (op == u"+" || op == u"-" || op == u"*" || op == u"/" || op == u"//" || op == u"%" || op == u"^") {
          double unused = 0;
          if (!arith_number(f, unused) || !arith_number(g, unused)) return eval_fail();
        }
        if (op == u"+") {
          if (f.kind == Value::K::Str || g.kind == Value::K::Str) {
            return eval_ok(Value::string(js_string(f) + js_string(g)));
          }
          return eval_ok(Value::number(to_number(f) + to_number(g)));
        }
        if (op == u"-") return eval_ok(Value::number(to_number(f) - to_number(g)));
        if (op == u"*") return eval_ok(Value::number(to_number(f) * to_number(g)));
        if (op == u"/") return eval_ok(Value::number(to_number(f) / to_number(g)));
        if (op == u"//") return eval_ok(Value::number(std::floor(to_number(f) / to_number(g))));
        if (op == u"%") { const double a = to_number(f), b = to_number(g); return eval_ok(Value::number(a - std::floor(a / b) * b)); }
        if (op == u"^") return eval_ok(Value::number(std::pow(to_number(f), to_number(g))));
        if (op == u"..") return eval_ok(Value::string(js_string(f) + js_string(g)));
        const bool strict = f.kind == g.kind &&
                            (f.kind != Value::K::Num || f.n == g.n || (std::isnan(f.n) && std::isnan(g.n)) ||
                             (f.kind == Value::K::Tab && f.t == g.t) ||
                             (f.kind == Value::K::Str && f.s == g.s) ||
                             (f.kind == Value::K::Bool && f.b == g.b) ||
                             (f.kind == Value::K::Nil) || (f.kind == Value::K::Undefined));
        if (f.kind == Value::K::Tab || g.kind == Value::K::Tab) {
          const bool same = f.kind == Value::K::Tab && g.kind == Value::K::Tab && f.t == g.t;
          if (op == u"==") return eval_ok(Value::boolean(same));
          if (op == u"~=") return eval_ok(Value::boolean(!same));
          if (op == u"<") return eval_ok(Value::boolean(false));
          if (op == u"<=") return eval_ok(Value::boolean(false));
          if (op == u">") return eval_ok(Value::boolean(false));
          if (op == u">=") return eval_ok(Value::boolean(false));
          return eval_fail();
        }
        if (op == u"==") return eval_ok(Value::boolean(strict));
        if (op == u"~=") return eval_ok(Value::boolean(!strict));
        if (op == u"<" || op == u"<=" || op == u">" || op == u">=") {
          bool ordered = false;
          if (f.kind == Value::K::Str && g.kind == Value::K::Str) {
            ordered = true;
            const bool less = f.s < g.s;
            const bool equal = f.s == g.s;
            if (op == u"<") return eval_ok(Value::boolean(less));
            if (op == u"<=") return eval_ok(Value::boolean(less || equal));
            if (op == u">") return eval_ok(Value::boolean(!less && !equal));
            return eval_ok(Value::boolean(!less));
          }
          (void)ordered;
          const double a = to_number(f);
          const double b = to_number(g);
          if (std::isnan(a) || std::isnan(b)) return eval_ok(Value::boolean(false));
          if (op == u"<") return eval_ok(Value::boolean(a < b));
          if (op == u"<=") return eval_ok(Value::boolean(a <= b));
          if (op == u">") return eval_ok(Value::boolean(a > b));
          return eval_ok(Value::boolean(a >= b));
        }
        if (op == u"and") return eval_ok(truthy(f) ? g : f);
        if (op == u"or") return eval_ok(truthy(f) ? f : g);
        return eval_fail();
      } catch (...) {
        return eval_fail();
      }
    }
    case JK::Table: {
      auto table = std::make_shared<Table>();
      std::size_t next = 1;
      for (const auto& entry : node->list) {
        if (!entry) return eval_fail();
        Value key;
        if (!entry->ekey) {
          key = Value::number(static_cast<double>(next++));
        } else {
          const EvalResult entry_key = eval_constant(entry->a.get(), env);
          if (!entry_key.ok) return eval_fail();
          key = entry_key.value;
        }
        const EvalResult value = eval_constant(entry->b.get(), env);
        if (!value.ok) return eval_fail();
        table_set(table, key, value.value);
      }
      return eval_ok(Value::table(table));
    }
    default:
      return eval_fail();
  }
}

// ------------------------------------------------------------------ layout extraction (r/s/u)
std::optional<double> parse_number_key(const S& key) {
  // /^number:(-?\d+(?:\.\d+)?)$/
  const std::string prefix = "number:";
  std::string digits;
  for (char16_t unit : key) digits.push_back(static_cast<char>(unit & 0xFF));
  if (digits.rfind(prefix, 0) != 0) return std::nullopt;
  digits = digits.substr(prefix.size());
  if (digits.empty()) return std::nullopt;
  std::size_t at = 0;
  if (digits[0] == '-' || digits[0] == '+') at = 1;
  bool seen_digit = false;
  bool seen_dot = false;
  for (; at < digits.size(); ++at) {
    const char c = digits[at];
    if (c >= '0' && c <= '9') {
      seen_digit = true;
      continue;
    }
    if (c == '.' && !seen_dot) {
      seen_dot = true;
      continue;
    }
    return std::nullopt;
  }
  if (!seen_digit) return std::nullopt;
  return std::strtod(digits.c_str(), nullptr);
}

struct VmFields {
  S code;
  S constants;
  std::optional<S> children;
  std::optional<S> params;
  std::optional<S> captures;
  std::optional<S> vararg;
  std::optional<S> maxregister;
};

bool is_instruction(const Value& v) {
  if (v.kind != Value::K::Tab || !v.t) return false;
  const Value slot1 = table_get(v.t, Value::number(1));
  return slot1.kind == Value::K::Num;
}

std::optional<VmFields> extract_fields(const std::shared_ptr<Table>& root, const VmLayout& vm) {
  if (!root || !vm.codekey || !vm.constantskey) return std::nullopt;
  VmFields out;
  out.code = type_key(Value::number(*vm.codekey));
  out.constants = type_key(Value::number(*vm.constantskey));
  const Value code = table_get_raw(root, out.code);
  if (code.kind != Value::K::Tab || !code.t || code.t->array.empty()) return std::nullopt;
  for (const auto& slot : code.t->array) {
    if (!slot || !is_instruction(*slot)) return std::nullopt;
  }
  std::vector<std::pair<S, Value>> entries = root->values;
  const auto holds_table_code = [&](const Value& value) {
    if (value.kind != Value::K::Tab || !value.t || value.t->array.empty()) return false;
    for (const auto& slot : value.t->array) {
      if (!slot || slot->kind != Value::K::Tab) return false;
      const Value nested = table_get(slot->t, Value::number(*vm.codekey));
      if (nested.kind != Value::K::Tab) return false;
    }
    return true;
  };
  for (const auto& entry : entries) {
    if (holds_table_code(entry.second)) {
      out.children = entry.first;
      break;
    }
  }
  for (const auto& entry : entries) {
    const Value& value = entry.second;
    if (value.kind != Value::K::Tab || !value.t || value.t->array.empty()) continue;
    bool all = true;
    for (const auto& slot : value.t->array) {
      if (!slot || slot->kind != Value::K::Tab) {
        all = false;
        break;
      }
      const Value slot1 = table_get(slot->t, Value::number(1));
      const Value slot2 = table_get(slot->t, Value::number(2));
      if (slot1.kind != Value::K::Num || slot2.kind != Value::K::Bool) {
        all = false;
        break;
      }
    }
    if (all) {
      out.params = entry.first;
      break;
    }
  }
  for (const auto& entry : entries) {
    const Value& value = entry.second;
    if (value.kind != Value::K::Tab || !value.t || value.t->array.empty()) continue;
    bool all = true;
    for (const auto& slot : value.t->array) {
      if (!slot || slot->kind != Value::K::Tab) {
        all = false;
        break;
      }
      const Value slot1 = table_get(slot->t, Value::number(1));
      const Value slot2 = table_get(slot->t, Value::number(2));
      const bool mode_ok = slot1.kind == Value::K::Num && (slot1.n == 0 || slot1.n == 1);
      if (!mode_ok || slot2.kind != Value::K::Num) {
        all = false;
        break;
      }
    }
    if (all) {
      out.captures = entry.first;
      break;
    }
  }
  if (out.children) {
    const Value children = table_get_raw(root, *out.children);
    if (children.kind == Value::K::Tab && children.t) {
      std::shared_ptr<Table> first;
      for (const auto& slot : children.t->array) {
        if (slot && truthy(*slot)) {
          if (slot->kind == Value::K::Tab) first = slot->t;
          break;
        }
      }
      if (first) {
        if (!out.params) {
          for (const auto& entry : first->values) {
            const Value& value = entry.second;
            if (value.kind != Value::K::Tab || !value.t || value.t->array.empty()) continue;
            bool all = true;
            for (const auto& slot : value.t->array) {
              if (!slot || slot->kind != Value::K::Tab) {
                all = false;
                break;
              }
              const Value slot1 = table_get(slot->t, Value::number(1));
              const Value slot2 = table_get(slot->t, Value::number(2));
              if (slot1.kind != Value::K::Num || slot2.kind != Value::K::Bool) {
                all = false;
                break;
              }
            }
            if (all) {
              out.params = entry.first;
              break;
            }
          }
        }
        if (!out.captures) {
          for (const auto& entry : first->values) {
            const Value& value = entry.second;
            if (value.kind != Value::K::Tab || !value.t || value.t->array.empty()) continue;
            bool all = true;
            for (const auto& slot : value.t->array) {
              if (!slot || slot->kind != Value::K::Tab) {
                all = false;
                break;
              }
              const Value slot1 = table_get(slot->t, Value::number(1));
              const Value slot2 = table_get(slot->t, Value::number(2));
              const bool mode_ok = slot1.kind == Value::K::Num && (slot1.n == 0 || slot1.n == 1);
              if (!mode_ok || slot2.kind != Value::K::Num) {
                all = false;
                break;
              }
            }
            if (all) {
              out.captures = entry.first;
              break;
            }
          }
        }
      }
    }
  }
  for (const auto& entry : entries) {
    if (entry.second.kind == Value::K::Num && entry.first != out.code &&
        entry.first != out.constants) {
      out.maxregister = entry.first;
      break;
    }
  }
  for (const auto& entry : entries) {
    if (entry.second.kind == Value::K::Bool) {
      out.vararg = entry.first;
      break;
    }
  }
  if (!out.children) {
    for (const auto& entry : entries) {
      if (entry.second.kind == Value::K::Tab && entry.second.t && entry.second.t->array.empty() &&
          entry.first != out.constants && entry.first != out.code) {
        out.children = entry.first;
        break;
      }
    }
  }
  if (!out.params) {
    for (const auto& entry : entries) {
      if (entry.second.kind == Value::K::Tab && entry.second.t && entry.second.t->array.empty() &&
          entry.first != out.code && entry.first != out.constants &&
          entry.first != out.children.value_or(S())) {
        out.params = entry.first;
        break;
      }
    }
  }
  if (!out.captures) {
    for (const auto& entry : entries) {
      if (entry.second.kind == Value::K::Tab && entry.second.t && entry.second.t->array.empty() &&
          entry.first != out.code && entry.first != out.constants &&
          entry.first != out.children.value_or(S()) && entry.first != out.params.value_or(S())) {
        out.captures = entry.first;
        break;
      }
    }
  }
  if (!out.code.empty() && !out.constants.empty() && !out.children && !out.params &&
      !out.captures && !out.vararg) {
    return std::nullopt;
  }
  if (!out.children || !out.params || !out.captures || !out.vararg) return std::nullopt;
  return out;
}

struct VmFunction {
  std::shared_ptr<Table> table;
  std::vector<Value> code;
  std::vector<Value> constants;
  std::vector<VmFunction> children;
  std::vector<Value> captures;
  std::vector<Value> params;
  bool vararg = false;
  double maxregister = 0;
};

VmFunction build_function(const std::shared_ptr<Table>& table, const VmFields& fields);

VmFunction build_function(const std::shared_ptr<Table>& table, const VmFields& fields) {
  VmFunction out;
  out.table = table;
  const Value code = table_get_raw(table, fields.code);
  out.code = array_values(code.kind == Value::K::Tab ? code.t : nullptr);
  const Value constants = table_get_raw(table, fields.constants);
  out.constants = array_values(constants.kind == Value::K::Tab ? constants.t : nullptr);
  if (fields.children) {
    const Value children = table_get_raw(table, *fields.children);
    if (children.kind == Value::K::Tab && children.t) {
      for (const auto& slot : array_values(children.t)) {
        if (slot.kind != Value::K::Tab) continue;
        out.children.push_back(build_function(slot.t, fields));
      }
    }
  }
  out.captures = [&] {
    const Value captures = table_get_raw(table, fields.captures.value_or(S()));
    std::vector<Value> list;
    if (captures.kind == Value::K::Tab && captures.t) list = array_values(captures.t);
    return list;
  }();
  out.params = [&] {
    const Value params = table_get_raw(table, fields.params.value_or(S()));
    std::vector<Value> list;
    if (params.kind == Value::K::Tab && params.t) list = array_values(params.t);
    return list;
  }();
  out.vararg = table_get_raw(table, fields.vararg.value_or(S())).kind == Value::K::Bool &&
               table_get_raw(table, fields.vararg.value_or(S())).b;
  const Value maxregister =
      fields.maxregister ? table_get_raw(table, *fields.maxregister) : Value::undefined();
  out.maxregister = maxregister.kind == Value::K::Num ? maxregister.n : 0;
  return out;
}

// ------------------------------------------------------------------ opcode map (y/z/opcodeInfo)
struct OpcodeBlock {
  double id = 0;
  std::vector<JN*> statements;
};

std::vector<OpcodeBlock> collect_opcode_blocks(const VmLayout& vm) {
  std::vector<OpcodeBlock> out;
  if (!vm.whilenode) return out;
  walk_prune(*vm.whilenode, [&](JN& node) {
    if (node.kind != JK::If) return true;
    const JN* condition = unparen(node.a.get());
    if (!condition || condition->kind != JK::Binary || condition->str != u"==") return true;
    if (!is_name(condition->a.get(), vm.opcode)) return true;
    const JN* right = unparen(condition->b.get());
    if (!right || right->kind != JK::Number) return true;
    OpcodeBlock block;
    block.id = right->num;
    if (node.b && node.b->kind == JK::Block) {
      for (const auto& statement : node.b->list) {
        if (statement) block.statements.push_back(statement.get());
      }
    }
    out.push_back(std::move(block));
    return false;
  });
  return out;
}

// flow.js z(): classify one opcode block's statements.
std::optional<S> classify_block(const std::vector<JN*>& u, const VmLayout& vm,
                                const struct OpcodeInfo& info);

struct OpcodeInfo {
  VmLayout vm;
  S constantvariable;
  S temporaryvariable;
  S callvariable;
  S makevariable;
  S errorvariable;
  bool has_callvariable = false;
  bool has_makevariable = false;
  bool has_errorvariable = false;
  bool has_temporaryvariable = false;
};

OpcodeInfo make_opcode_info(const VmLayout& vm) {
  OpcodeInfo info;
  info.vm = vm;
  const std::vector<NP>& statements = vm.function->a->list;
  info.constantvariable =
      statements.empty() || statements[0]->kind != JK::LocalDeclaration || statements[0]->names.size() < 2
          ? S()
          : statements[0]->names[1];
  const std::set<S> registers = [&] {
    std::set<S> out;
    out.insert(vm.instruction);
    out.insert(vm.opcode);
    for (const auto& operand : vm.operands) out.insert(operand);
    return out;
  }();
  const JN* local_decl = nullptr;
  for (const auto& statement : statements) {
    if (statement && statement->kind == JK::LocalDeclaration) {
      bool includes_instruction = false;
      for (const auto& name : statement->names) {
        if (name == vm.instruction) includes_instruction = true;
      }
      if (includes_instruction) {
        local_decl = statement.get();
        break;
      }
    }
  }
  if (local_decl) {
    for (const auto& name : local_decl->names) {
      if (!registers.count(name)) {
        info.temporaryvariable = name;
        info.has_temporaryvariable = true;
        break;
      }
    }
  }
  const std::set<S> internal = [&] {
    std::set<S> out;
    out.insert(vm.opcode);
    out.insert(vm.instruction);
    out.insert(vm.programcounter);
    for (const auto& param : vm.params) out.insert(param);
    return out;
  }();
  if (vm.whilenode) {
    walk_prune(*vm.whilenode, [&](JN& node) {
      if (node.kind != JK::Call) return true;
      const JN* base = unparen(node.a.get());
      if (!base || base->kind != JK::Name) return true;
      const S& name = base->str;
      if (name == u"make") {
        info.makevariable = name;
        info.has_makevariable = true;
      }
      if (name == u"u" || name == u"error") {
        info.errorvariable = name;
        info.has_errorvariable = true;
      }
      if (!internal.count(name)) {
        info.callvariable = name;
        info.has_callvariable = true;
      }
      return true;
    });
  }
  return info;
}

std::optional<S> classify_block(const std::vector<JN*>& u, const VmLayout& vm,
                                const OpcodeInfo& info) {
  const std::vector<S>& operands = vm.operands;
  if (operands.size() != 4) return std::nullopt;
  const S& c = operands[0];
  const S& d = operands[1];
  const S& e = operands[2];
  const S& f = operands[3];
  const S& g = vm.params.size() > 3 ? vm.params[3] : S();
  const S& h = vm.params.size() > 1 ? vm.params[1] : S();
  const S& i = vm.params.size() > 2 ? vm.params[2] : S();
  const S& l = vm.params.size() > 4 ? vm.params[4] : S();
  const S n = info.has_temporaryvariable ? info.temporaryvariable : u"V";
  const S p = vm.programcounter;

  const auto q = [&](const JN* node) { return index_on(node, g, std::nullopt); };
  const auto r = [&](const JN* node) { return index_on(node, h, std::nullopt); };
  const auto s = [&](const JN* node) { return index_on(node, i, std::nullopt); };
  const auto t = [&](const JN* node, const S& name) { return index_on(node, info.constantvariable, name); };
  const auto w = [&](const JN* node, auto&& target_ok, auto&& expr_ok) {
    return assign_pair(node, target_ok, expr_ok);
  };

  JN* y_node = nullptr;
  for (JN* statement : u) {
    if (statement && statement->kind == JK::Assignment) {
      y_node = statement;
      break;
    }
  }
  const JN* z_expr = y_node && !y_node->list2.empty() ? y_node->list2[0].get() : nullptr;

  for (JN* statement : u) {
    if (statement && statement->kind == JK::Return && statement->list.empty()) return u"RETURN0";
  }
  if (some_assign(u, [&](JN& target) {
        return target.kind == JK::Name && target.str == p && !target.str.empty() &&
               is_name(&target, p);
      })) {
    // JMP: targets[0] is the program counter name and expressions[0] is operand c.
    for (JN* statement : u) {
      if (!statement || statement->kind != JK::Assignment) continue;
      if (statement->list.size() != 1 || statement->list2.empty()) continue;
      if (is_name(statement->list[0].get(), p) && is_name(statement->list2[0].get(), c)) {
        return u"JMP";
      }
    }
  }
  if (w(y_node, [&](JN& target) { return q(&target); },
        [&](JN& expr) { return expr.kind == JK::Nil; })) {
    return u"NIL";
  }
  if (w(y_node, [&](JN& target) { return q(&target); }, [&](JN& expr) { return is_name(&expr, l); })) {
    return u"VARARG";
  }
  if (w(y_node, [&](JN& target) { return q(&target); },
        [&](JN& expr) { return expr.kind == JK::Table && expr.list.empty(); })) {
    return u"TABLE";
  }
  if (some_assign(u, [&](JN& target) {
        if (!q(&target)) return false;
        JN* statement = nullptr;
        return statement == nullptr;
      })) {
    // CELL: target is a cell slot, expression is a one-field table around the temporary.
    for (JN* statement : u) {
      if (!statement || statement->kind != JK::Assignment) continue;
      if (statement->list.size() != 1 || statement->list2.size() != 1) continue;
      if (!q(&*statement->list[0])) continue;
      const JN* expr = unparen(statement->list2[0].get());
      if (!expr || expr->kind != JK::Table || expr->list.size() != 1) continue;
      const JN* entry = expr->list[0].get();
      if (entry && entry->b && is_name(entry->b.get(), n)) return u"CELL";
    }
  }
  if (w(y_node, [&](JN& target) { return q(&target); },
        [&](JN& expr) { return t(&expr, d); })) {
    return u"LOAD";
  }
  if (w(y_node, [&](JN& target) { return q(&target); },
        [&](JN& expr) {
          const JN* flat = unparen(&expr);
          return flat && flat->kind == JK::Index && is_name(flat->a.get(), i) &&
                 t(flat->b.get(), d);
        })) {
    return u"GLOBAL";
  }
  if (w(y_node, [&](JN& target) { return q(&target); }, [&](JN& expr) { return q(&expr); })) {
    return u"MOVE";
  }
  if (w(y_node, [&](JN& target) { return q(&target); },
        [&](JN& expr) {
          const JN* flat = unparen(&expr);
          return flat && flat->kind == JK::Unary && q(flat->a.get());
        })) {
    const JN* flat = unparen(z_expr);
    if (flat && flat->kind == JK::Unary) {
      if (flat->str == u"not") return u"NOT";
      if (flat->str == u"-") return u"NEG";
      if (flat->str == u"#") return u"LEN";
    }
  }
  if (w(y_node, [&](JN& target) { return q(&target); },
        [&](JN& expr) {
          const JN* flat = unparen(&expr);
          return flat && flat->kind == JK::Binary && q(flat->a.get()) && r(flat->b.get());
        })) {
    const JN* flat = unparen(z_expr);
    if (flat && flat->kind == JK::Binary) {
      static const std::map<S, S> table = {
          {u"+", u"ADD"},  {u"-", u"SUB"},   {u"*", u"MUL"},   {u"/", u"DIV"},
          {u"%", u"MOD"},  {u"^", u"POW"},   {u"..", u"CONCAT"}, {u"<", u"LT"},
          {u"<=", u"LE"},  {u">", u"GT"},    {u">=", u"GE"},   {u"==", u"EQ"},
          {u"~=", u"NE"},
      };
      const auto found = table.find(flat->str);
      if (found != table.end()) return found->second;
      return std::optional<S>(std::nullopt);
    }
  }
  if (w(y_node, [&](JN& target) { return q(&target); },
        [&](JN& expr) {
          const JN* flat = unparen(&expr);
          if (!flat || flat->kind != JK::Index || !q(flat->a.get())) return false;
          const auto slot = number_index(flat->b.get());
          return slot && *slot == 1;
        })) {
    return u"GETCELL";
  }
  if (w(y_node, [&](JN& target) { return q(&target); },
        [&](JN& expr) {
          const JN* flat = unparen(&expr);
          if (!flat || flat->kind != JK::Index || !r(flat->a.get())) return false;
          const auto slot = number_index(flat->b.get());
          return slot && *slot == 1;
        })) {
    return u"GETUP";
  }
  if (w(y_node, [&](JN& target) { return q(&target); },
        [&](JN& expr) {
          const JN* flat = unparen(&expr);
          return flat && flat->kind == JK::Index && q(flat->a.get()) && q(flat->b.get());
        })) {
    return u"GETTABLE";
  }
  if (w(y_node, [&](JN& target) { return q(&target); },
        [&](JN& expr) {
          const JN* flat = unparen(&expr);
          return flat && flat->kind == JK::Index && q(flat->a.get()) &&
                 !number_index(flat->b.get()) && is_name(flat->b.get(), e);
        })) {
    return u"TAKE";
  }
  if (some_assign(u, [&](JN& target) {
        const JN* flat = unparen(&target);
        if (!flat || flat->kind != JK::Index || !r(flat->a.get())) return false;
        const auto slot = number_index(flat->b.get());
        if (!slot || *slot != 1) return false;
        JN* statement = nullptr;
        (void)statement;
        return true;
      })) {
    // SETUP / SETCELL / SETTABLE / SETGLOBAL need both sides of the assignment.
    for (JN* statement : u) {
      if (!statement || statement->kind != JK::Assignment) continue;
      if (statement->list.size() != 1 || statement->list2.size() != 1) continue;
      const JN* target = unparen(statement->list[0].get());
      const JN* expr = unparen(statement->list2[0].get());
      if (!target || target->kind != JK::Index || !expr) continue;
      const auto target_slot = number_index(target->b.get());
      if (r(target->a.get()) && target_slot && *target_slot == 1 && q(expr)) return u"SETUP";
      if (q(target->a.get()) && target_slot && *target_slot == 1 && q(expr)) return u"SETCELL";
      if (q(target->a.get()) && q(target->b.get()) && r(expr)) return u"SETTABLE";
      if (is_name(target->a.get(), i) && target->b && t(target->b.get(), c) && q(expr)) {
        return u"SETGLOBAL";
      }
    }
  }
  bool uses_param0_index = false;
  for (JN* statement : u) {
    if (!statement) continue;
    walk_prune(*statement, [&](JN& node) {
      if (node.kind == JK::Index && is_name(node.a.get(), vm.params[0])) {
        uses_param0_index = true;
        return false;
      }
      return true;
    });
  }
  if (some_assign(u, [&](JN& target) {
        if (!q(&target)) return false;
        JN* statement = nullptr;
        return statement == nullptr;
      })) {
    // CLOSURE: target cell, expression calls the closure factory, a NumericFor is present.
    bool closure = false;
    for (JN* statement : u) {
      if (!statement || statement->kind != JK::Assignment) continue;
      if (statement->list.size() != 1 || statement->list2.size() != 1) continue;
      if (!q(&*statement->list[0])) continue;
      const JN* expr = unparen(statement->list2[0].get());
      if (!expr || expr->kind != JK::Call) continue;
      bool has_for = false;
      for (JN* other : u) {
        if (other && other->kind == JK::NumericFor) has_for = true;
      }
      if (has_for && uses_param0_index) closure = true;
    }
    if (closure) return u"CLOSURE";
  }
  for (JN* statement : u) {
    if (!statement || statement->kind != JK::NumericFor) continue;
    if (!statement->d || statement->d->kind != JK::Block) continue;
    for (const auto& inner : statement->d->list) {
      if (!inner || inner->kind != JK::Assignment || inner->list.empty()) continue;
      const JN* target = unparen(inner->list[0].get());
      if (!target || target->kind != JK::Index || !q(target)) continue;
      if (!target->b || target->b->kind != JK::Index) continue;
      if (is_name(target->b->a.get(), c)) return u"CLEARS";
    }
  }
  for (JN* statement : u) {
    if (statement && statement->kind == JK::GenericFor) return u"ARGS";
  }
  for (JN* statement : u) {
    if (!statement || statement->kind != JK::NumericFor) continue;
    for (JN* other : u) {
      if (!other || other->kind != JK::Assignment || other->list.empty()) continue;
      if (is_name(other->list[0].get(), n)) return u"EXPAND";
    }
  }
  for (JN* statement : u) {
    if (!statement || statement->kind != JK::If) continue;
    const JN* condition = unparen(statement->a.get());
    if (!condition || condition->kind != JK::Binary || condition->str != u"~=") continue;
    if (index_on(condition->a.get(), g, f)) return u"FORCHECK";
  }
  for (JN* statement : u) {
    if (!statement || statement->kind != JK::CallStatement) continue;
    const JN* call = unparen(statement->a.get());
    if (!call || call->kind != JK::Call) continue;
    if (info.has_errorvariable && is_name(call->a.get(), info.errorvariable)) return u"FORPREP";
  }
  const JN* last_return = nullptr;
  for (JN* statement : u) {
    if (statement && statement->kind == JK::Return) last_return = statement;
  }
  if (last_return) {
    const std::vector<NP>& expressions = last_return->list;
    if (expressions.size() == 1 && index_on(expressions[0].get(), g, c)) return u"RETURN1";
    if (expressions.size() == 2) {
      bool both = true;
      for (std::size_t index = 0; index < 2; ++index) {
        const S& name = index ? d : c;
        if (!index_on(expressions[index].get(), g, name)) both = false;
      }
      if (both) return u"RETURN2";
    }
    if (expressions.size() == 3) {
      const S names[3] = {c, d, e};
      bool all = true;
      for (std::size_t index = 0; index < 3; ++index) {
        if (!index_on(expressions[index].get(), g, names[index])) all = false;
      }
      if (all) return u"RETURN3";
    }
    for (const auto& expression : expressions) {
      const JN* flat = unparen(expression.get());
      if (!flat || flat->kind != JK::Call) continue;
      if (flat->list.size() == 3) {
        const JN* second = unparen(flat->list[1].get());
        const JN* third = unparen(flat->list[2].get());
        if (second && second->kind == JK::Number && second->num == 1 && third &&
            third->kind == JK::Index) {
          return u"RETURN";
        }
      }
      if (flat->list.size() == 1) {
        const JN* only = unparen(flat->list[0].get());
        if (only && only->kind == JK::Call) return u"TAILCALL";
      }
      const std::size_t count = std::min<std::size_t>(3, flat->list.size());
      return u"TAILCALL" + S(1, static_cast<char16_t>(u'0' + count));
    }
  }
  std::vector<JN*> calls;
  const auto collect_calls = [&](const std::vector<NP>& statements) {
    for (const auto& statement : statements) {
      if (!statement) continue;
      walk_prune(*statement, [&](JN& node) {
        if (node.kind != JK::Call) return true;
        const JN* base = unparen(node.a.get());
        if (!base || base->kind != JK::Name) return true;
        const S name = base->str;
        bool assigned = false;
        for (JN* other : u) {
          if (!other || other->kind != JK::Assignment) continue;
          for (const auto& target : other->list) {
            if (is_name(target.get(), name)) assigned = true;
          }
          for (const auto& value : other->list2) {
            const JN* flat = unparen(value.get());
            if (flat && flat->kind == JK::Index && q(flat->a.get())) assigned = true;
          }
        }
        if (assigned || (info.has_callvariable && name == info.callvariable)) calls.push_back(&node);
        return true;
      });
    }
  };
  {
    std::vector<NP> view;
    for (JN* statement : u) view.emplace_back();  // placeholder, unused
    (void)view;
  }
  for (JN* statement : u) {
    if (!statement) continue;
    walk_prune(*statement, [&](JN& node) {
      if (node.kind != JK::Call) return true;
      const JN* base = unparen(node.a.get());
      if (!base || base->kind != JK::Name) return true;
      const S name = base->str;
      bool assigned = false;
      for (JN* other : u) {
        if (!other || other->kind != JK::Assignment) continue;
        for (const auto& target : other->list) {
          if (is_name(target.get(), name)) assigned = true;
        }
        for (const auto& value : other->list2) {
          const JN* flat = unparen(value.get());
          if (flat && flat->kind == JK::Index && q(flat->a.get())) assigned = true;
        }
      }
      if (assigned || (info.has_callvariable && name == info.callvariable)) calls.push_back(&node);
      return true;
    });
  }
  if (!calls.empty()) {
    JN* call = calls.back();
    const bool tail = call->list.size() == 1 && unparen(call->list[0].get()) &&
                     unparen(call->list[0].get())->kind == JK::Call;
    bool has_return = false;
    for (JN* statement : u) {
      if (statement && statement->kind == JK::Return) has_return = true;
    }
    if (tail) return has_return ? S(u"TAILCALL") : S(u"CALL");
    const std::size_t count = std::min<std::size_t>(3, call->list.size());
    const S suffix = S(1, static_cast<char16_t>(u'0' + count));
    return has_return ? u"TAILCALL" + suffix : u"CALL" + suffix;
  }
  for (JN* statement : u) {
    if (!statement || statement->kind != JK::If) continue;
    const JN* condition = unparen(statement->a.get());
    if (condition && condition->kind == JK::Unary && condition->str == u"not") return u"JFALSE";
    if (condition && condition->kind == JK::Name && info.has_temporaryvariable &&
        condition->str == info.temporaryvariable) {
      return u"JTRUE";
    }
  }
  return std::nullopt;
}

struct OpcodeMap {
  std::map<double, S> map;
  OpcodeInfo info;
};

OpcodeMap build_opcode_map(JN& root, const VmLayout& vm) {
  OpcodeInfo info = make_opcode_info(vm);
  OpcodeMap out;
  out.info = info;
  for (const OpcodeBlock& block : collect_opcode_blocks(vm)) {
    const auto classified = classify_block(block.statements, vm, info);
    if (classified) out.map[block.id] = *classified;
  }
  return out;
}

// ------------------------------------------------------------------ decompiler (ai)
struct Upvalue {
  S expression;
  S source;
  bool cell = false;
};

struct DecompileContext {
  std::vector<Upvalue> upvalues;
  std::map<double, S> parentregisters;
  std::set<double> parentcells;
};

std::optional<S> decompile_function(const VmFunction& fn, const DecompileContext& ctx,
                                    bool is_root, const VmLayout& vm,
                                    const std::map<double, S>& opcodes, const VmFields& fields,
                                    std::set<const VmFunction*>& active);

std::optional<S> decompile_function(const VmFunction& fn, const DecompileContext& ctx,
                                    bool is_root, const VmLayout& vm,
                                    const std::map<double, S>& opcodes, const VmFields& fields,
                                    std::set<const VmFunction*>& active) {
  if (active.count(&fn)) return std::nullopt;
  active.insert(&fn);
  struct Guard {
    std::set<const VmFunction*>& set;
    const VmFunction* fn;
    ~Guard() { set.erase(fn); }
  } guard{active, &fn};

  const std::size_t slots = [&] {
    double max_register = fn.maxregister > 0 ? fn.maxregister : 0;
    for (const Value& instruction : fn.code) {
      if (instruction.kind != Value::K::Tab || !instruction.t) continue;
      const Value slot1 = table_get(instruction.t, Value::number(1));
      double head = slot1.kind == Value::K::Num ? slot1.n : 0;
      if (head < 0) head = 0;
      if (head > max_register) max_register = head;
      for (int slot = 2; slot <= 5; ++slot) {
        const Value value = table_get(instruction.t, Value::number(slot));
        const double number = value.kind == Value::K::Num ? value.n : 0;
        const double floored = std::floor(number);
        const double candidate = (number == floored && number > 0) ? number : 0;
        if (candidate > max_register) max_register = candidate;
      }
    }
    return static_cast<std::size_t>(max_register);
  }();
  const auto reg = [](double index) { return u"v" + number_text_js(index); };
  const auto reg_or_nil = [&](const Value& value) {
    if (value.kind == Value::K::Num && value.n != 0 && !std::isnan(value.n)) return reg(value.n);
    return S(u"nil");
  };
  std::vector<S> lines;
  std::vector<Upvalue> ups;
  for (std::size_t index = 0; index < fn.captures.size(); ++index) {
    const Value& capture = fn.captures[index];
    if (capture.kind != Value::K::Tab || !capture.t) continue;
    const Value mode = table_get(capture.t, Value::number(1));
    const Value slot = table_get(capture.t, Value::number(2));
    const double mode_n = mode.kind == Value::K::Num ? mode.n : -1;
    const double slot_n = slot.kind == Value::K::Num ? slot.n : 0;
    S source = u"nil";
    bool cell = false;
    if (mode_n == 0) {
      const auto found = ctx.parentregisters.find(slot_n);
      source = found != ctx.parentregisters.end() ? found->second : reg(slot_n);
      cell = ctx.parentcells.count(slot_n) > 0;
    } else if (mode_n == 1 && static_cast<std::size_t>(slot_n) < ctx.upvalues.size()) {
      source = ctx.upvalues[static_cast<std::size_t>(slot_n)].expression;
      cell = ctx.upvalues[static_cast<std::size_t>(slot_n)].cell;
    }
    const S expression = u"up" + number_text_js(static_cast<double>(index + 1));
    ups.push_back(Upvalue{expression, source, cell});
  }
  if (!is_root) {
    for (const Upvalue& up : ups) {
      lines.push_back(u"local " + up.expression + u" = " + up.source);
    }
  }
  std::vector<S> registers;
  for (std::size_t index = 1; index <= slots; ++index) {
    registers.push_back(reg(static_cast<double>(index)));
  }
  if (!registers.empty()) lines.push_back(u"local " + [&] {
    S joined;
    for (std::size_t i = 0; i < registers.size(); ++i) {
      if (i) joined += u", ";
      joined += registers[i];
    }
    return joined;
  }());
  std::set<double> cell_params;
  if (!is_root) {
    for (std::size_t index = 0; index < fn.params.size(); ++index) {
      const Value& param = fn.params[index];
      if (param.kind != Value::K::Tab || !param.t) continue;
      const Value mode = table_get(param.t, Value::number(1));
      const Value captured = table_get(param.t, Value::number(2));
      const double register_n = mode.kind == Value::K::Num ? mode.n : 0;
      const S name = u"p" + number_text_js(static_cast<double>(index + 1));
      if (captured.kind == Value::K::Bool && captured.b) {
        cell_params.insert(register_n);
        lines.push_back(reg(register_n) + u" = { " + name + u" }");
      } else {
        lines.push_back(reg(register_n) + u" = " + name);
      }
    }
    if (fn.vararg) lines.push_back(u"local varargs = { ... }");
  }
  const auto constant = [&](const Value& key) -> Value {
    const double index = to_number(key);
    const std::size_t at = static_cast<std::size_t>((std::isnan(index) ? 0 : index) || 1);
    const std::size_t slot = at > 0 ? at - 1 : 0;
    if (slot >= fn.constants.size()) return Value::undefined();
    return fn.constants[slot];
  };
  const auto up_at = [&](const Value& key) -> S {
    const double index = to_number(key);
    const std::size_t at = static_cast<std::size_t>((std::isnan(index) ? 0 : index) || 1);
    const std::size_t slot = at > 0 ? at - 1 : 0;
    if (slot >= ups.size()) return u"nil";
    return ups[slot].cell ? ups[slot].expression + u"[1]" : ups[slot].expression;
  };
  const auto regs_of = [&](const Value& value) {
    std::vector<S> out;
    if (value.kind == Value::K::Tab && value.t) {
      for (const Value& item : array_values(value.t)) {
        if (item.kind == Value::K::Num) out.push_back(reg_or_nil(item));
      }
    }
    return out;
  };
  const auto call_text = [](const S& target, const std::vector<S>& args) {
    S out = target + u"(";
    for (std::size_t i = 0; i < args.size(); ++i) {
      if (i) out += u", ";
      out += args[i];
    }
    return out + u")";
  };
  std::set<double> captured_registers;
  for (const Value& param : fn.params) {
    if (param.kind != Value::K::Tab || !param.t) continue;
    const Value captured = table_get(param.t, Value::number(2));
    const Value mode = table_get(param.t, Value::number(1));
    if (captured.kind == Value::K::Bool && captured.b && mode.kind == Value::K::Num) {
      captured_registers.insert(mode.n);
    }
  }
  static const std::set<S> bail = {u"JMP", u"JFALSE", u"JTRUE", u"FORCHECK", u"FORPREP",
                                   u"CLOSURE?"};
  for (const Value& instruction : fn.code) {
    if (instruction.kind != Value::K::Tab || !instruction.t) return std::nullopt;
    const Value id_value = table_get(instruction.t, Value::number(1));
    if (id_value.kind != Value::K::Num) return std::nullopt;
    const auto found = opcodes.find(id_value.n);
    if (found == opcodes.end() || bail.count(found->second)) return std::nullopt;
    const S& op = found->second;
    const auto slot_value = [&](int slot) -> Value {
      if (slot < 0 || static_cast<std::size_t>(slot) >= vm.operandslots.size()) {
        return Value::undefined();
      }
      const auto index = vm.operandslots[static_cast<std::size_t>(slot)];
      if (!index) return Value::undefined();
      return table_get(instruction.t, Value::number(*index));
    };
    const Value h = slot_value(0);
    const Value j = slot_value(1);
    const Value u = slot_value(2);
    const Value v = slot_value(3);
    const S w = reg_or_nil(h);
    const S x = reg_or_nil(j);
    const S y = reg_or_nil(u);
    bool returned = false;
    if (op == u"NIL" || op == u"CLEAR") {
      lines.push_back(w + u" = nil");
    } else if (op == u"LOAD") {
      lines.push_back(w + u" = " + literal_text(constant(j)));
    } else if (op == u"MOVE") {
      lines.push_back(w + u" = " + x);
    } else if (op == u"GLOBAL") {
      lines.push_back(w + u" = " + global_access(constant(j)));
    } else if (op == u"SETGLOBAL") {
      lines.push_back(global_access(constant(h)) + u" = " + x);
    } else if (op == u"VARARG") {
      lines.push_back(w + u" = varargs");
    } else if (op == u"TABLE") {
      lines.push_back(w + u" = {}");
    } else if (op == u"CELL") {
      captured_registers.insert(h.kind == Value::K::Num ? h.n : 0);
      lines.push_back(w + u" = { " + x + u" }");
    } else if (op == u"GETCELL") {
      lines.push_back(w + u" = " + x + u"[1]");
    } else if (op == u"SETCELL") {
      lines.push_back(w + u"[1] = " + x);
    } else if (op == u"GETUP") {
      lines.push_back(w + u" = " + up_at(j));
    } else if (op == u"SETUP") {
      const double index = to_number(h);
      const std::size_t at = static_cast<std::size_t>((std::isnan(index) ? 0 : index) || 1);
      const std::size_t slot = at > 0 ? at - 1 : 0;
      const S target = slot < ups.size() ? ups[slot].expression : S(u"nil");
      lines.push_back(target + u"[1] = " + x);
    } else if (op == u"GETTABLE") {
      lines.push_back(w + u" = " + x + u"[" + y + u"]");
    } else if (op == u"TAKE") {
      lines.push_back(w + u" = " + x + u"[" + literal_text(u) + u"]");
    } else if (op == u"SETTABLE") {
      lines.push_back(w + u"[" + x + u"] = " + y);
    } else if (op == u"ADD" || op == u"SUB" || op == u"MUL" || op == u"DIV" || op == u"MOD" ||
               op == u"POW" || op == u"CONCAT" || op == u"LT" || op == u"LE" || op == u"GT" ||
               op == u"GE" || op == u"EQ" || op == u"NE") {
      static const std::map<S, S> ops = {
          {u"ADD", u"+"},   {u"SUB", u"-"},   {u"MUL", u"*"},   {u"DIV", u"/"},
          {u"MOD", u"%"},   {u"POW", u"^"},   {u"CONCAT", u".."}, {u"LT", u"<"},
          {u"LE", u"<="},   {u"GT", u">"},    {u"GE", u">="},   {u"EQ", u"=="},
          {u"NE", u"~="},
      };
      lines.push_back(w + u" = " + x + u" " + ops.at(op) + u" " + y);
    } else if (op == u"NOT") {
      lines.push_back(w + u" = not " + x);
    } else if (op == u"NEG") {
      lines.push_back(w + u" = -" + x);
    } else if (op == u"LEN") {
      lines.push_back(w + u" = #" + x);
    } else if (op == u"CLOSURE") {
      const double index = to_number(j);
      const std::size_t at = static_cast<std::size_t>((std::isnan(index) ? 0 : index) || 1);
      const std::size_t slot = at > 0 ? at - 1 : 0;
      if (slot >= fn.children.size()) return std::nullopt;
      DecompileContext child_ctx;
      child_ctx.upvalues = ups;
      for (std::size_t i = 1; i <= slots; ++i) {
        child_ctx.parentregisters[static_cast<double>(i)] = reg(static_cast<double>(i));
      }
      child_ctx.parentcells = cell_params;
      const auto body = decompile_function(fn.children[slot], child_ctx, false, vm, opcodes, fields,
                                           active);
      if (!body) return std::nullopt;
      std::vector<S> params;
      for (std::size_t i = 0; i < fn.children[slot].params.size(); ++i) {
        params.push_back(u"p" + number_text_js(static_cast<double>(i + 1)));
      }
      S indented;
      const S body_text = *body;
      std::size_t start = 0;
      bool first = true;
      while (start <= body_text.size()) {
        const std::size_t end = body_text.find(u'\n', start);
        const S line = body_text.substr(start, end == S::npos ? S::npos : end - start);
        if (!first) indented += u"\n";
        indented += u"  " + line;
        first = false;
        if (end == S::npos) break;
        start = end + 1;
      }
      lines.push_back(w + u" = function(" + [&] {
        S joined;
        for (std::size_t i = 0; i < params.size(); ++i) {
          if (i) joined += u", ";
          joined += params[i];
        }
        return joined;
      }() + u")\n" + indented + u"\nend");
    } else if (op == u"ARGS") {
      const std::vector<S> args = regs_of(j);
      const double extra = to_number(u);
      const S joined = [&] {
        S text;
        for (std::size_t i = 0; i < args.size(); ++i) {
          if (i) text += u", ";
          text += args[i];
        }
        return text;
      }();
      if (extra != 0 && !std::isnan(extra)) {
        lines.push_back(w + u" = { " + joined + (args.empty() ? S() : S(u", ")) + u"unpack(" +
                             reg_or_nil(u) + u") }");
      } else {
        lines.push_back(w + u" = { " + joined + u" }");
      }
    } else if (op == u"EXPAND") {
      lines.push_back(u"for i = 1, #" + y + u" do " + w + u"[" + x + u" + i - 1] = " + y +
                      u"[i] end");
    } else if (op == u"CLEARS") {
      if (h.kind == Value::K::Tab && h.t) {
        for (const Value& item : array_values(h.t)) {
          if (item.kind == Value::K::Num) lines.push_back(reg_or_nil(item) + u" = nil");
        }
      }
    } else if (op == u"CALL" || op == u"CALL0" || op == u"CALL1" || op == u"CALL2" ||
               op == u"CALL3") {
      const S text = op == u"CALL" ? x + u"(unpack(" + y + u"))" : call_text(x, regs_of(u));
      const double results = to_number(v);
      if (results == 0 || op == u"CALL0") lines.push_back(text);
      else if (results < 0 && !std::isnan(results)) lines.push_back(w + u" = { " + text + u" }");
      else lines.push_back(w + u" = " + text);
    } else if (op == u"TAILCALL") {
      lines.push_back(u"return " + w + u"(unpack(" + x + u"))");
      returned = true;
    } else if (op == u"TAILCALL0" || op == u"TAILCALL1" || op == u"TAILCALL2" ||
               op == u"TAILCALL3") {
      lines.push_back(u"return " + call_text(w, regs_of(j)));
      returned = true;
    } else if (op == u"RETURN") {
      lines.push_back(u"return unpack(" + w + u")");
      returned = true;
    } else if (op == u"RETURN0") {
      lines.push_back(u"return");
      returned = true;
    } else if (op == u"RETURN1") {
      lines.push_back(u"return " + w);
      returned = true;
    } else if (op == u"RETURN2") {
      lines.push_back(u"return " + w + u", " + x);
      returned = true;
    } else if (op == u"RETURN3") {
      lines.push_back(u"return " + w + u", " + x + u", " + y);
      returned = true;
    } else {
      return std::nullopt;
    }
    if (returned) break;
  }
  S out;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    if (i) out += u"\n";
    out += lines[i];
  }
  return out;
}

// ------------------------------------------------------------------ recover/identify
// flow.js ak(): the lexical gate.
bool regex_search(const S& text, const std::regex& pattern) {
  std::string bytes;
  bytes.reserve(text.size());
  for (char16_t unit : text) bytes.push_back(static_cast<char>(unit & 0xFF));
  return std::regex_search(bytes, pattern);
}

}  // namespace

bool identify(const std::u16string& source) {
  static const std::regex first(
      R"(local\s+function\s+[A-Za-z_]\w*\s*\([^)]*\)\s+local\s+\w+\s*=\s*\{\s*\})");
  static const std::regex second(R"(for\s+\w+\s*=\s*1\s*,\s*#?\w+)");
  static const std::regex third(R"(unknown VM opcode)");
  static const std::regex fourth(R"(getfenv)");
  static const std::regex fifth(R"(setfenv)");
  static const std::regex sixth(R"(newproxy)");
  static const std::regex seventh(R"(tonumber)");
  static const std::regex eighth(R"(ipairs)");
  static const std::regex ninth(R"(return\s*\(\s*function)");
  static const std::regex tenth(R"(local\s+\w+\s*=\s*\{[^\n]{0,240}__len[^\n]{0,240}__index)");
  if (source.empty()) return false;
  const bool a = regex_search(source, first) && regex_search(source, second) &&
                 regex_search(source, third);
  const bool b = regex_search(source, fourth) && regex_search(source, fifth) &&
                 regex_search(source, sixth) && regex_search(source, seventh) &&
                 regex_search(source, eighth) && regex_search(source, ninth);
  const bool c = regex_search(source, fourth) && regex_search(source, fifth) &&
                 regex_search(source, ninth) && regex_search(source, tenth);
  return a || b || c;
}

std::optional<Recovered> recover(const std::u16string& source,
                                 const std::function<js::NP&()>& get_chunk) {
  if (source.size() < 200) return std::nullopt;
  if (source.find(u"while") == S::npos || source.find(u"function") == S::npos) {
    return std::nullopt;
  }
  JN& chunk = *get_chunk();
  const auto vm_opt = find_dispatcher(chunk);
  if (!vm_opt) return std::nullopt;
  const VmLayout& vm = *vm_opt;
  const auto shards_opt = find_shards(chunk);
  if (!shards_opt) return std::nullopt;
  const auto root_table = build_shards(*shards_opt);
  if (!root_table) return std::nullopt;
  const Value entry = table_get_raw(root_table, type_key(Value::number(1)));
  if (entry.kind != Value::K::Tab || !entry.t) return std::nullopt;
  const auto fields_opt = extract_fields(entry.t, vm);
  if (!fields_opt) return std::nullopt;
  const VmFunction tree = build_function(entry.t, *fields_opt);
  if (tree.code.empty()) return std::nullopt;
  const OpcodeMap opcode_map = build_opcode_map(chunk, vm);
  if (opcode_map.map.empty()) return std::nullopt;
  std::set<const VmFunction*> active;
  DecompileContext root_ctx;
  const auto text = decompile_function(tree, root_ctx, true, vm,
                                       [&] {
                                         std::map<double, S> out;
                                         for (const auto& entry : opcode_map.map) {
                                           out[entry.first] = entry.second;
                                         }
                                         return out;
                                       }(),
                                       *fields_opt, active);
  if (!text) return std::nullopt;
  Recovered out;
  out.code = *text;
  out.notes.push_back(
      "new-vm: rebuilt scattered VM data and lowered the unflattened VM program");
  out.kind = "new-prometheus-vm";
  return out;
}

}  // namespace newvm
}  // namespace prometheus
