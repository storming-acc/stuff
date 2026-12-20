#include "evaluator.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include "js_number.hpp"
#include "lua_pattern.hpp"
#include <sstream>
#include <optional>
#include <regex>

namespace prometheus {
namespace evaluator {
namespace {

using V = runtime::Value;
using Values = std::vector<V>;
using Table = runtime::Table;
using Cell = runtime::Cell;
using js::JK;
using js::JN;
using js::NP;
using js::S;

std::string utf8(const S& text) {
  std::string out;
  for (std::size_t i = 0; i < text.size(); ++i) {
    char32_t c = text[i];
    if (c >= 0xD800 && c <= 0xDBFF && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF) {
      c = 0x10000 + ((c - 0xD800) << 10) + (text[i + 1] - 0xDC00);
      i += 1;
    }
    if (c < 0x80) {
      out += static_cast<char>(c);
    } else if (c < 0x800) {
      out += static_cast<char>(0xC0 | (c >> 6));
      out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
      out += static_cast<char>(0xE0 | (c >> 12));
      out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
      out += static_cast<char>(0xF0 | (c >> 18));
      out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
      out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (c & 0x3F));
    }
  }
  return out;
}

struct Frame {
  Values varargs;
};

struct Scope {
  Scope* parent = nullptr;
  Frame* frame = nullptr;
  std::map<S, Cell*> cells;
};

struct LuaFunction : runtime::Function {
  const JN* node = nullptr;  // the Function node (flow.js LuaFunction.node)
  const JN* body = nullptr;
  const std::vector<S>* params = nullptr;
  bool vararg = false;
  Scope* closure = nullptr;  bool is_closure() const override { return true; }
};

using NativeFn = std::function<Values(Machine::Impl&, Values&)>;

struct NativeFunction : runtime::Function {
  NativeFn fn;
};

enum class Flow { None, Break, Continue, Return };

struct Signal {
  Flow flow = Flow::None;
  Values values;
};

// A reference from flow.js br(): a cell, or a base value and a key.
struct Ref {
  Cell* cell = nullptr;
  V base;
  V key;
};

bool is_nil(const V& v) { return std::holds_alternative<std::monostate>(v); }

// flow.js truthy(): nil and false are false.
bool lua_truthy(const V& v) {
  if (is_nil(v)) return false;
  if (const bool* b = std::get_if<bool>(&v)) return *b;
  return true;
}

// JavaScript truthiness, used where flow.js tests a plain value with `if` (0 and "" are false).
bool js_truthy(const V& v) {
  if (is_nil(v)) return false;
  if (const bool* b = std::get_if<bool>(&v)) return *b;
  if (const double* d = std::get_if<double>(&v)) return *d != 0 && !std::isnan(*d);
  if (const std::string* s = std::get_if<std::string>(&v)) return !s->empty();
  return true;
}

Table* as_table(const V& v) {
  auto* p = std::get_if<Table*>(&v);
  return p ? *p : nullptr;
}

LuaFunction* as_lua(const V& v) {
  auto* p = std::get_if<runtime::Function*>(&v);
  return p ? dynamic_cast<LuaFunction*>(*p) : nullptr;
}

NativeFunction* as_native(const V& v) {
  auto* p = std::get_if<runtime::Function*>(&v);
  return p ? dynamic_cast<NativeFunction*>(*p) : nullptr;
}

bool is_function_value(const V& v) { return as_lua(v) != nullptr || as_native(v) != nullptr; }

bool is_number(const V& v) { return std::holds_alternative<double>(v); }
bool is_string(const V& v) { return std::holds_alternative<std::string>(v); }

V first(const Values& values) { return values.empty() ? V() : values.front(); }

bool raw_equal(const V& a, const V& b) {
  if (a.index() != b.index()) return false;
  if (is_nil(a)) return true;
  if (const bool* x = std::get_if<bool>(&a)) return *x == std::get<bool>(b);
  if (const double* x = std::get_if<double>(&a)) return *x == std::get<double>(b);
  if (const std::string* x = std::get_if<std::string>(&a)) return *x == std::get<std::string>(b);
  if (const Table* const* x = std::get_if<Table*>(&a)) return *x == std::get<Table*>(b);
  return std::get<runtime::Function*>(a) == std::get<runtime::Function*>(b);
}

// flow.js q(): the text of a number (integers below 1e15). Other numbers are not ported.
std::string number_text(double x) { return js_number::number_text(x); }

// flow.js o() / the string branch of l(): a Lua number from a number or numeric string.
std::optional<double> to_number(const V& v) {
  if (const double* d = std::get_if<double>(&v)) return *d;
  const std::string* text = std::get_if<std::string>(&v);
  if (!text) return std::nullopt;
  auto is_space = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; };
  std::size_t begin = 0;
  std::size_t end = text->size();
  while (begin < end && is_space((*text)[begin])) begin += 1;
  while (end > begin && is_space((*text)[end - 1])) end -= 1;
  const std::string body = text->substr(begin, end - begin);
  if (body.empty()) return std::nullopt;
  static const std::regex hex(R"(^[-+]?0[xX][0-9a-fA-F]+$)");
  static const std::regex decimal(R"(^[-+]?(\d+\.?\d*|\.\d+)([eE][-+]?\d+)?$)");
  if (std::regex_match(body, hex)) {
    const bool negative = body[0] == '-';
    std::size_t start = (body[0] == '-' || body[0] == '+') ? 1 : 0;
    double value = 0;
    for (std::size_t i = start + 2; i < body.size(); ++i) {
      const char c = body[i];
      const int digit = c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10;
      value = value * 16 + digit;
    }
    return negative ? -value : value;
  }
  if (std::regex_match(body, decimal)) return std::strtod(body.c_str(), nullptr);
  return std::nullopt;
}

// flow.js key text inside template strings (q() then the template's String conversion).
std::string key_text(const V& key) {
  if (is_nil(key)) return "undefined";
  if (const bool* b = std::get_if<bool>(&key)) return *b ? "true" : "false";
  if (is_number(key)) return number_text(std::get<double>(key));
  if (is_string(key)) return std::get<std::string>(key);
  return "[object Object]";
}

}  // namespace

std::string type_name(const V& value) {
  if (is_nil(value)) return "nil";
  if (std::holds_alternative<bool>(value)) return "boolean";
  if (is_number(value)) return "number";
  if (is_string(value)) return "string";
  if (std::holds_alternative<Table*>(value)) return "table";
  if (is_function_value(value)) return "function";
  return "userdata";
}

struct Machine::Impl {
  Options options;
  long steps = 0;
  int depth = 0;  // flow.js ze
  long swallow_count = 0;  // flow.js a.swallows (pcall and xpcall)
  std::deque<std::unique_ptr<Table>> tables;
  std::deque<std::unique_ptr<Cell>> cells;
  std::deque<std::unique_ptr<LuaFunction>> functions;
  std::deque<std::unique_ptr<NativeFunction>> natives;
  std::deque<std::unique_ptr<Scope>> scopes;
  std::deque<std::unique_ptr<Frame>> frames;
  std::deque<std::unique_ptr<std::vector<S>>> param_lists;
  Table* globals = nullptr;
  Scope* root = nullptr;
  std::map<const void*, long> addresses;  // flow.js addresses (tostring of tables and functions)
  long address_counter = 4096;            // flow.js _n

  explicit Impl(Options opts) : options(opts) {
    globals = new_table();
    frames.push_back(std::make_unique<Frame>());
    root = new_scope(nullptr);
    root->frame = frames.back().get();
    install();
  }

  // ----- allocation -------------------------------------------------------------------------

  Table* new_table() {
    tables.push_back(std::make_unique<Table>());
    tables.back()->stamp = runtime::fresh();
    return tables.back().get();
  }

  Cell* new_cell(const V& value) {
    cells.push_back(std::make_unique<Cell>());
    cells.back()->stamp = runtime::fresh();
    cells.back()->value = value;
    return cells.back().get();
  }

  Scope* new_scope(Scope* parent) {
    scopes.push_back(std::make_unique<Scope>());
    Scope* scope = scopes.back().get();
    scope->parent = parent;
    scope->frame = parent ? parent->frame : nullptr;
    return scope;
  }

  Frame* new_frame() {
    frames.push_back(std::make_unique<Frame>());
    return frames.back().get();
  }

  LuaFunction* new_lua_function(const JN* body, const std::vector<S>* params, bool vararg, Scope* closure,
                                const std::string& name) {
    functions.push_back(std::make_unique<LuaFunction>());
    LuaFunction* fn = functions.back().get();
    fn->body = body;
    fn->params = params;
    fn->vararg = vararg;
    fn->closure = closure;
    fn->name = name;
    return fn;
  }

  // flow.js Scope.declare: a new cell (with a stamp) replaces the name in this scope.
  Cell* declare(Scope* scope, const S& name, const V& value) {
    Cell* cell = new_cell(value);
    scope->cells[name] = cell;
    return cell;
  }

  Cell* lookup(Scope* scope, const S& name) {
    for (Scope* s = scope; s; s = s->parent) {
      const auto found = s->cells.find(name);
      if (found != s->cells.end()) return found->second;
    }
    return nullptr;
  }

  // ----- table, math and string libraries (flow.js modules m, n, w) -------------------------

  NativeFunction* native(const char* name, NativeFn fn) {
    natives.push_back(std::make_unique<NativeFunction>());
    NativeFunction* f = natives.back().get();
    f->name = name;
    f->fn = std::move(fn);
    return f;
  }

  static V arg(const Values& a, std::size_t i) { return i < a.size() ? a[i] : V(); }

  static double num_arg(const Values& a, std::size_t i, const char* who) {
    const std::optional<double> n = to_number(arg(a, i));
    if (!n) throw LuaError(std::string(who) + ": number expected");
    return *n;
  }

  static Table* table_arg(const Values& a, std::size_t i, const char* who) {
    Table* t = as_table(arg(a, i));
    if (!t) throw LuaError(std::string(who) + ": expected table");
    return t;
  }

  static std::string text_arg(const Values& a, std::size_t i, const char* who) {
    const V v = arg(a, i);
    if (is_string(v)) return std::get<std::string>(v);
    if (is_number(v)) return number_text(std::get<double>(v));
    throw LuaError(std::string(who) + ": string expected");
  }

  void put(Table* t, const char* name, runtime::Function* f) {
    t->set(V(std::string(name)), V(f));
  }

  // flow.js `Math.floor` on an argument, as a Lua integer-valued double.
  static double floor_arg(const Values& a, std::size_t i, const char* who) {
    return std::floor(num_arg(a, i, who));
  }

  // flow.js stdlib base functions (module u, k): type, tostring, tonumber, raw*, select, ipairs, ...
  void install_base_globals() {
    globals->set(V(std::string("_VERSION")), V(std::string("Lua 5.1")));
    globals->set(V(std::string("_G")), V(globals));
    put(globals, "type", native("type", [](Impl&, Values& args) -> Values {
      const V v = arg(args, 0);
      if (is_nil(v)) return {V(std::string("nil"))};
      if (std::holds_alternative<bool>(v)) return {V(std::string("boolean"))};
      if (is_number(v)) return {V(std::string("number"))};
      if (is_string(v)) return {V(std::string("string"))};
      if (as_table(v)) return {V(std::string("table"))};
      return {V(std::string("function"))};
    }));
    put(globals, "tostring", native("tostring", [](Impl& impl, Values& args) -> Values {
      return {V(impl.tostring_text(arg(args, 0)))};
    }));
    put(globals, "tonumber", native("tonumber", [](Impl&, Values& args) -> Values {
      if (args.size() < 2 || is_nil(args[1])) {
        const std::optional<double> n = to_number(arg(args, 0));
        return {n ? V(*n) : V()};
      }
      const double base = std::floor(num_arg(args, 1, "tonumber"));
      if (!is_string(arg(args, 0))) return {V()};
      std::string text = std::get<std::string>(arg(args, 0));
      const std::size_t begin = text.find_first_not_of(" \t\r\n\f\v");
      if (begin == std::string::npos) return {V()};
      const std::size_t end = text.find_last_not_of(" \t\r\n\f\v");
      text = text.substr(begin, end - begin + 1);
      bool negative = false;
      std::size_t i = 0;
      if (i < text.size() && (text[i] == '+' || text[i] == '-')) negative = text[i++] == '-';
      if (base == 16 && text.size() >= i + 2 && text[i] == '0' && (text[i + 1] == 'x' || text[i + 1] == 'X')) i += 2;
      double value = 0;
      bool any = false;
      for (; i < text.size(); ++i) {
        const int c = std::tolower(static_cast<unsigned char>(text[i]));
        int digit = -1;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'z') digit = c - 'a' + 10;
        if (digit < 0 || digit >= base) break;
        value = value * base + digit;
        any = true;
      }
      if (!any) return {V()};
      return {V(negative ? -value : value)};
    }));
    put(globals, "rawget", native("rawget", [](Impl&, Values& args) -> Values {
      Table* t = as_table(arg(args, 0));
      return {t ? t->get(arg(args, 1)) : V()};
    }));
    put(globals, "rawset", native("rawset", [](Impl&, Values& args) -> Values {
      Table* t = as_table(arg(args, 0));
      if (t) t->set(arg(args, 1), arg(args, 2));
      return {arg(args, 0)};
    }));
    put(globals, "rawequal", native("rawequal", [](Impl&, Values& args) -> Values {
      return {V(raw_equal(arg(args, 0), arg(args, 1)))};
    }));
    put(globals, "getmetatable", native("getmetatable", [](Impl&, Values& args) -> Values {
      Table* t = as_table(arg(args, 0));
      if (!t || !t->metatable) return {V()};
      const V guard = t->metatable->get(V(std::string("__metatable")));
      return {is_nil(guard) ? V(t->metatable) : guard};
    }));
    put(globals, "assert", native("assert", [](Impl&, Values& args) -> Values {
      if (!lua_truthy(arg(args, 0))) {
        const V message = arg(args, 1);
        throw LuaError(is_nil(message) ? std::string("assertion failed!") : key_text(message));
      }
      return args;
    }));
    put(globals, "select", native("select", [](Impl&, Values& args) -> Values {
      const V n = arg(args, 0);
      const double total = static_cast<double>(args.size() > 0 ? args.size() - 1 : 0);
      if (is_string(n) && std::get<std::string>(n) == "#") return {V(total)};
      const double f = std::floor(num_arg(args, 0, "select"));
      const double start = f < 0 ? total + f : f - 1;
      Values out;
      for (double i = std::max(start, 0.0); i < total; i += 1) out.push_back(args[static_cast<std::size_t>(i) + 1]);
      return out;
    }));
    NativeFunction* next = native("next", [](Impl&, Values& args) -> Values {
      Table* t = as_table(arg(args, 0));
      if (!t) throw LuaError("next: expected table");
      const std::vector<V> keys = t->keys();
      const V key = arg(args, 1);
      if (is_nil(key)) return keys.empty() ? Values{V()} : Values{keys[0], t->get(keys[0])};
      for (std::size_t i = 0; i < keys.size(); ++i) {
        if (!raw_equal(keys[i], key)) continue;
        if (i + 1 == keys.size()) return {V()};
        return {keys[i + 1], t->get(keys[i + 1])};
      }
      return {V()};
    });
    globals->set(V(std::string("next")), V(static_cast<runtime::Function*>(next)));
    put(globals, "pairs", native("pairs", [next](Impl&, Values& args) -> Values {
      if (!as_table(arg(args, 0))) throw LuaError("bad argument to pairs");
      return {V(static_cast<runtime::Function*>(next)), arg(args, 0), V()};
    }));
    NativeFunction* iterator = native("ipairs_next", [](Impl& impl, Values& args) -> Values {
      const double i = std::floor(num_arg(args, 1, "ipairs")) + 1;
      const V value = impl.index(arg(args, 0), V(i));
      if (is_nil(value)) return {V()};
      return {V(i), value};
    });
    put(globals, "ipairs", native("ipairs", [iterator](Impl&, Values& args) -> Values {
      return {V(static_cast<runtime::Function*>(iterator)), arg(args, 0), V(0.0)};
    }));
    put(globals, "unpack", native("unpack", [](Impl&, Values& args) -> Values {
      Table* t = as_table(arg(args, 0));
      if (!t) return {};
      const double from = args.size() < 2 || is_nil(args[1]) ? 1 : std::floor(num_arg(args, 1, "unpack"));
      const double to = args.size() < 3 || is_nil(args[2]) ? static_cast<double>(t->length())
                                                          : std::floor(num_arg(args, 2, "unpack"));
      Values out;
      for (double a = from; a <= to; a += 1) out.push_back(t->get(V(a)));
      return out;
    }));
  }

  void install_libraries() {
    install_base_globals();
    // ---- table (flow.js module m) ----
    Table* tbl = new_table();
    put(tbl, "insert", native("insert", [](Impl& impl, Values& args) -> Values {
      Table* t = table_arg(args, 0, "table.insert");
      if (args.size() <= 2) {
        t->set(V(static_cast<double>(t->length() + 1)), arg(args, 1));
        return {};
      }
      const double pos = std::floor(num_arg(args, 1, "table.insert"));
      const std::size_t n = t->length();
      for (double a = static_cast<double>(n); a >= pos; a -= 1) {
        t->set(V(a + 1), t->get(V(a)));
      }
      t->set(V(pos), arg(args, 2));
      (void)impl;
      return {};
    }));
    put(tbl, "remove", native("remove", [](Impl&, Values& args) -> Values {
      Table* t = table_arg(args, 0, "table.remove");
      const double e = static_cast<double>(t->length());
      const double h = args.size() < 2 || is_nil(args[1]) ? e : std::floor(num_arg(args, 1, "table.remove"));
      if (e == 0) return {V()};
      const V removed = t->get(V(h));
      for (double a = h; a < e; a += 1) t->set(V(a), t->get(V(a + 1)));
      t->set(V(e), V());
      return {removed};
    }));
    put(tbl, "concat", native("concat", [](Impl&, Values& args) -> Values {
      Table* t = table_arg(args, 0, "table.concat");
      const std::string sep = args.size() < 2 || is_nil(args[1]) ? std::string() : text_arg(args, 1, "table.concat");
      const double from = args.size() < 3 || is_nil(args[2]) ? 1 : std::floor(num_arg(args, 2, "table.concat"));
      const double to = args.size() < 4 || is_nil(args[3]) ? static_cast<double>(t->length())
                                                          : std::floor(num_arg(args, 3, "table.concat"));
      std::string out;
      bool first = true;
      for (double a = from; a <= to; a += 1) {
        const V item = t->get(V(a));
        if (!is_string(item) && !is_number(item)) {
          throw LuaError("table.concat: invalid value at index " + number_text(a));
        }
        if (!first) out += sep;
        first = false;
        out += is_string(item) ? std::get<std::string>(item) : number_text(std::get<double>(item));
      }
      return {V(out)};
    }));
    put(tbl, "unpack", native("unpack", [](Impl&, Values& args) -> Values {
      Table* t = as_table(arg(args, 0));
      if (!t) return {};
      const double from = args.size() < 2 || is_nil(args[1]) ? 1 : std::floor(num_arg(args, 1, "unpack"));
      const double to = args.size() < 3 || is_nil(args[2]) ? static_cast<double>(t->length())
                                                          : std::floor(num_arg(args, 2, "unpack"));
      Values out;
      for (double a = from; a <= to; a += 1) out.push_back(t->get(V(a)));
      return out;
    }));
    put(tbl, "pack", native("pack", [](Impl& impl, Values& args) -> Values {
      Table* t = impl.new_table();
      for (std::size_t i = 0; i < args.size(); ++i) t->set(V(static_cast<double>(i + 1)), args[i]);
      t->set(V(std::string("n")), V(static_cast<double>(args.size())));
      return {V(t)};
    }));
    put(tbl, "sort", native("sort", [](Impl& impl, Values& args) -> Values {
      Table* t = table_arg(args, 0, "table.sort");
      const V comparator = arg(args, 1);
      Values items = t->values_1_to_length();
      auto less = [&](const V& a, const V& b) -> bool {
        if (!is_nil(comparator)) {
          Values r = impl.call(comparator, {a, b});
          return !r.empty() && lua_truthy(r[0]);
        }
        if (is_number(a) && is_number(b)) return std::get<double>(a) < std::get<double>(b);
        if (is_string(a) && is_string(b)) return std::get<std::string>(a) < std::get<std::string>(b);
        throw LuaError("attempt to compare values");
      };
      std::stable_sort(items.begin(), items.end(), less);
      for (std::size_t i = 0; i < items.size(); ++i) t->set(V(static_cast<double>(i + 1)), items[i]);
      return {};
    }));
    globals->set(V(std::string("table")), V(tbl));

    // ---- math (flow.js module n) ----
    Table* math = new_table();
    auto unary = [&](const char* name, double (*f)(double)) {
      std::string captured = name;
      put(math, name, native(name, [f, captured](Impl&, Values& args) -> Values {
        return {V(f(num_arg(args, 0, captured.c_str())))};
      }));
    };
    unary("floor", [](double x) { return std::floor(x); });
    unary("ceil", [](double x) { return std::ceil(x); });
    unary("abs", [](double x) { return std::fabs(x); });
    unary("sqrt", [](double x) { return std::sqrt(x); });
    unary("sin", [](double x) { return std::sin(x); });
    unary("cos", [](double x) { return std::cos(x); });
    unary("tan", [](double x) { return std::tan(x); });
    unary("exp", [](double x) { return std::exp(x); });
    unary("log10", [](double x) { return std::log10(x); });
    put(math, "log", native("log", [](Impl&, Values& args) -> Values {
      const double x = num_arg(args, 0, "log");
      if (args.size() < 2 || is_nil(args[1])) return {V(std::log(x))};
      return {V(std::log(x) / std::log(num_arg(args, 1, "log")))};
    }));
    put(math, "pow", native("pow", [](Impl&, Values& args) -> Values {
      return {V(std::pow(num_arg(args, 0, "pow"), num_arg(args, 1, "pow")))};
    }));
    put(math, "fmod", native("fmod", [](Impl&, Values& args) -> Values {
      return {V(std::fmod(num_arg(args, 0, "fmod"), num_arg(args, 1, "fmod")))};
    }));
    put(math, "modf", native("modf", [](Impl&, Values& args) -> Values {
      const double x = num_arg(args, 0, "modf");
      const double whole = x >= 0 ? std::floor(x) : std::ceil(x);
      return {V(whole), V(x - whole)};
    }));
    put(math, "max", native("max", [](Impl&, Values& args) -> Values {
      double best = -HUGE_VAL;
      for (std::size_t i = 0; i < args.size(); ++i) {
        const double x = num_arg(args, i, "max");
        if (std::isnan(x) || std::isnan(best)) best = std::nan("");
        else if (x > best) best = x;
      }
      return {V(best)};
    }));
    put(math, "min", native("min", [](Impl&, Values& args) -> Values {
      double best = HUGE_VAL;
      for (std::size_t i = 0; i < args.size(); ++i) {
        const double x = num_arg(args, i, "min");
        if (std::isnan(x) || std::isnan(best)) best = std::nan("");
        else if (x < best) best = x;
      }
      return {V(best)};
    }));
    math->set(V(std::string("huge")), V(HUGE_VAL));
    math->set(V(std::string("pi")), V(3.141592653589793));
    // flow.js r(): xorshift32 with the seed 625341585 (randomseed sets floor(x)>>>0, or 1 when zero).
    auto rng = std::make_shared<std::uint32_t>(625341585u);
    auto next_random = [rng]() -> double {
      std::uint32_t b = *rng;
      b ^= b << 13;
      b ^= b >> 17;
      b ^= b << 5;
      *rng = b;
      return static_cast<double>(b) / 4294967296.0;
    };
    put(math, "random", native("random", [next_random](Impl&, Values& args) -> Values {
      const double d = next_random();
      if (args.empty()) return {V(d)};
      const double lo = args.size() == 1 ? 1 : std::floor(num_arg(args, 0, "random"));
      const double hi = args.size() == 1 ? std::floor(num_arg(args, 0, "random")) : std::floor(num_arg(args, 1, "random"));
      return {V(lo + std::floor(d * (hi - lo + 1)))};
    }));
    put(math, "randomseed", native("randomseed", [rng](Impl&, Values& args) -> Values {
      const double x = std::floor(args.empty() ? 0 : num_arg(args, 0, "randomseed"));
      const double u = std::isfinite(x) ? std::fmod(x < 0 ? x + 4294967296.0 : x, 4294967296.0) : 0;
      *rng = static_cast<std::uint32_t>(u);
      if (*rng == 0) *rng = 1;
      return {};
    }));
    globals->set(V(std::string("math")), V(math));

    // ---- string (flow.js module w): the subset without patterns and format ----
    Table* str = new_table();
    put(str, "len", native("len", [](Impl&, Values& args) -> Values {
      return {V(static_cast<double>(text_arg(args, 0, "len").size()))};
    }));
    put(str, "sub", native("sub", [](Impl&, Values& args) -> Values {
      const std::string s = text_arg(args, 0, "sub");
      const double n = static_cast<double>(s.size());
      double from = args.size() < 2 || is_nil(args[1]) ? 1 : std::floor(num_arg(args, 1, "sub"));
      double to = args.size() < 3 || is_nil(args[2]) ? -1 : std::floor(num_arg(args, 2, "sub"));
      from = from < 0 ? std::max(n + from + 1, 1.0) : std::max(from, 1.0);
      to = to < 0 ? n + to + 1 : std::min(to, n);
      if (from > to) return {V(std::string())};
      return {V(s.substr(static_cast<std::size_t>(from) - 1, static_cast<std::size_t>(to - from + 1)))};
    }));
    put(str, "upper", native("upper", [](Impl&, Values& args) -> Values {
      std::string s = text_arg(args, 0, "upper");
      for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
      return {V(s)};
    }));
    put(str, "lower", native("lower", [](Impl&, Values& args) -> Values {
      std::string s = text_arg(args, 0, "lower");
      for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      return {V(s)};
    }));
    put(str, "reverse", native("reverse", [](Impl&, Values& args) -> Values {
      std::string s = text_arg(args, 0, "reverse");
      std::reverse(s.begin(), s.end());
      return {V(s)};
    }));
    put(str, "rep", native("rep", [](Impl&, Values& args) -> Values {
      const std::string s = text_arg(args, 0, "rep");
      const double count = std::floor(num_arg(args, 1, "rep"));
      const std::string sep = args.size() < 3 || is_nil(args[2]) ? std::string() : text_arg(args, 2, "rep");
      if (count <= 0) return {V(std::string())};
      std::string out;
      for (double i = 0; i < count; i += 1) {
        if (i > 0) out += sep;
        out += s;
      }
      return {V(out)};
    }));
    put(str, "byte", native("byte", [](Impl&, Values& args) -> Values {
      const std::string s = text_arg(args, 0, "byte");
      const double n = static_cast<double>(s.size());
      double from = args.size() < 2 || is_nil(args[1]) ? 1 : std::floor(num_arg(args, 1, "byte"));
      double to = args.size() < 3 || is_nil(args[2]) ? from : std::floor(num_arg(args, 2, "byte"));
      from = from < 0 ? std::max(n + from + 1, 1.0) : std::max(from, 1.0);
      to = to < 0 ? n + to + 1 : std::min(to, n);
      Values out;
      for (double a = from; a <= to; a += 1) {
        out.push_back(V(static_cast<double>(static_cast<unsigned char>(s[static_cast<std::size_t>(a) - 1]))));
      }
      return out;
    }));
    put(str, "char", native("char", [](Impl&, Values& args) -> Values {
      std::string out;
      for (std::size_t i = 0; i < args.size(); ++i) {
        out += static_cast<char>(static_cast<unsigned char>(static_cast<long long>(floor_arg(args, i, "char")) & 255));
      }
      return {V(out)};
    }));
    // ---- pattern functions (flow.js module w: u = find/match, v = gmatch, t = gsub) ----
    // flow.js j(a, b, d): a string argument (numbers are converted), else "who: arg #n expected string".
    auto js_string = [](const Values& a, std::size_t i, const char* who) -> std::string {
      const V v = arg(a, i);
      if (is_string(v)) return std::get<std::string>(v);
      if (is_number(v)) return number_text(std::get<double>(v));
      throw LuaError(std::string(who) + ": arg #" + std::to_string(i + 1) + " expected string, got " + type_name(v));
    };
    // flow.js l(a, b, d): an optional number with a default.
    auto optional_number = [](const Values& a, std::size_t i, double fallback) -> double {
      const V v = arg(a, i);
      if (is_nil(v)) return fallback;
      const std::optional<double> n = to_number(v);
      return n ? *n : fallback;
    };
    // flow.js m(a, b): a start position (negative counts from the end).
    auto start_position = [](double a, double length) -> double {
      if (a >= 0) return a;
      return -a > length ? 0 : length + a + 1;
    };
    auto capture_value = [](const lua_pattern::Capture& c) -> V {
      return c.is_position ? V(static_cast<double>(c.position)) : V(c.text);
    };
    auto capture_values = [capture_value](const std::vector<lua_pattern::Capture>& caps) -> Values {
      Values out;
      for (const auto& c : caps) out.push_back(capture_value(c));
      return out;
    };
    // flow.js u(a, b, d): find (d false) and match (d true).
    auto find_like = [js_string, optional_number, start_position, capture_values](bool match_mode) {
      const char* who = match_mode ? "match" : "find";
      return [=](Impl&, Values& args) -> Values {
        const std::string src = js_string(args, 0, who);
        const std::string pat = js_string(args, 1, who);
        const double length = static_cast<double>(src.size());
        const double h = start_position(optional_number(args, 2, 1), length);
        const bool plain = lua_truthy(arg(args, 3));
        const double k = std::max(0.0, h - 1);
        if (k > length) return {V()};
        if (!match_mode && plain) {
          const std::size_t at = src.find(pat, static_cast<std::size_t>(k));
          if (at == std::string::npos) return {V()};
          return {V(static_cast<double>(at + 1)), V(static_cast<double>(at + pat.size()))};
        }
        const auto found = lua_pattern::find(src, pat, static_cast<long>(k));
        if (!found) return {V()};
        if (match_mode) return capture_values(found->captures);
        Values out{V(static_cast<double>(found->start + 1)), V(static_cast<double>(found->end))};
        if (found->level > 0) {
          for (const V& value : capture_values(found->captures)) out.push_back(value);
        }
        return out;
      };
    };
    put(str, "find", native("find", find_like(false)));
    put(str, "match", native("match", find_like(true)));
    // flow.js v(a, b): gmatch. The iterator keeps its position between calls.
    put(str, "gmatch", native("gmatch", [this, js_string](Impl&, Values& args) -> Values {
      const std::string src = js_string(args, 0, "gmatch");
      const std::string pat = js_string(args, 1, "gmatch");
      auto position = std::make_shared<long>(0);
      NativeFunction* iterator = native("gmatch_iterator", [src, pat, position](Impl&, Values&) -> Values {
        const long length = static_cast<long>(src.size());
        for (; *position <= length;) {
          lua_pattern::Matcher matcher(src, pat);
          const long end = matcher.match(*position, 0);
          if (end != -1) {
            const long from = *position;
            const auto caps = matcher.captures(from, end);
            *position = end > from ? end : from + 1;
            Values out;
            for (const auto& c : caps) out.push_back(c.is_position ? V(static_cast<double>(c.position)) : V(c.text));
            return out;
          }
          *position += 1;
        }
        return {V()};
      });
      return {V(static_cast<runtime::Function*>(iterator))};
    }));
    // flow.js r(a, b, d): the replacement string with %0..%9 and %%.
    auto expand = [](const std::string& repl, const std::string& whole, const std::vector<lua_pattern::Capture>& caps) {
      std::string out;
      for (std::size_t g = 0; g < repl.size(); ++g) {
        const char h = repl[g];
        if (h != '%') {
          out += h;
          continue;
        }
        if (g + 1 >= repl.size()) throw LuaError("gsub: invalid '%' in replacement");
        const char i = repl[++g];
        if (i == '%') {
          out += '%';
        } else if (i >= '0' && i <= '9') {
          if (i == '0') {
            out += whole;
          } else {
            const std::size_t index = static_cast<std::size_t>(i - '1');
            if (index >= caps.size()) {
              out += "undefined";  // flow.js concatenates a missing capture as "undefined"
            } else {
              out += caps[index].is_position ? number_text(static_cast<double>(caps[index].position)) : caps[index].text;
            }
          }
        } else {
          throw LuaError("gsub: invalid '%' in replacement");
        }
      }
      return out;
    };
    // flow.js t(a, b): gsub.
    put(str, "gsub", native("gsub", [this, js_string, optional_number, expand, capture_value, capture_values](Impl& impl, Values& args) -> Values {
      const std::string src = js_string(args, 0, "gsub");
      const std::string pat = js_string(args, 1, "gsub");
      const V repl = arg(args, 2);
      const double limit = optional_number(args, 3, HUGE_VAL);
      const bool anchored = !pat.empty() && pat[0] == '^';
      const long length = static_cast<long>(src.size());
      std::string out;
      long n = 0;
      double count = 0;
      while (count < limit) {
        lua_pattern::Matcher matcher(src, pat);
        const long j = matcher.match(n, anchored ? 1 : 0);
        if (j != -1) {
          count += 1;
          const std::string whole = lua_pattern::js_slice(src, n, j);
          const auto caps = matcher.captures(n, j);
          V replacement;
          if (is_string(repl) || is_number(repl)) {
            const std::string text = is_string(repl) ? std::get<std::string>(repl) : number_text(std::get<double>(repl));
            replacement = V(expand(text, whole, caps));
          } else if (as_table(repl)) {
            replacement = as_table(repl)->get(capture_value(caps[0]));
          } else if (std::holds_alternative<runtime::Function*>(repl)) {
            const Values result = impl.call(repl, capture_values(caps));
            replacement = result.empty() ? V() : result[0];
          } else {
            throw LuaError("gsub: invalid replacement type");
          }
          if (is_nil(replacement) || (std::holds_alternative<bool>(replacement) && !std::get<bool>(replacement))) {
            out += whole;
          } else if (is_number(replacement)) {
            out += number_text(std::get<double>(replacement));
          } else if (is_string(replacement)) {
            out += std::get<std::string>(replacement);
          } else {
            throw LuaError("gsub: invalid replacement value");
          }
          if (j > n) {
            n = j;
          } else {
            if (n < length) out += src[static_cast<std::size_t>(n)];
            n += 1;
          }
        } else {
          if (n < length) out += src[static_cast<std::size_t>(n)];
          n += 1;
        }
        if (n > length || anchored) break;
      }
      if (n < length) out += src.substr(static_cast<std::size_t>(n));
      return {V(out), V(count)};
    }));
    // ---- string.format (flow.js q: the loop, n: one conversion) ----
    auto number_of = [](const V& v) -> double {
      // flow.js k([e], 0, "format"): the argument number is always reported as #1 there.
      const std::optional<double> n = to_number(v);
      if (!n) throw LuaError("format: arg #1 expected number, got " + type_name(v));
      return *n;
    };
    auto pad_start = [](std::string text, long width, char fill) -> std::string {
      if (static_cast<long>(text.size()) < width) text.insert(0, static_cast<std::size_t>(width) - text.size(), fill);
      return text;
    };
    auto to_upper = [](std::string text) -> std::string {
      for (char& c : text) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
      return text;
    };
    auto format_spec = [this, number_of, pad_start, to_upper](const std::string& spec, const V& value) -> std::string {
      const char g = spec.back();
      const std::string inner = spec.size() >= 2 ? spec.substr(1, spec.size() - 2) : std::string();
      // flow.js regex /^([-+ #0]*)(\d*)(?:\.(\d+))?$/ on the inner text (no match: no flags, width or precision).
      std::string flags;
      std::string width_text;
      std::string precision_text;
      bool has_precision = false;
      {
        std::size_t i = 0;
        while (i < inner.size() && std::string("-+ #0").find(inner[i]) != std::string::npos) flags += inner[i++];
        const std::size_t w = i;
        while (i < inner.size() && inner[i] >= '0' && inner[i] <= '9') i += 1;
        width_text = inner.substr(w, i - w);
        bool matched = true;
        if (i < inner.size() && inner[i] == '.') {
          i += 1;
          const std::size_t p = i;
          while (i < inner.size() && inner[i] >= '0' && inner[i] <= '9') i += 1;
          if (i == p) matched = false;
          precision_text = inner.substr(p, i - p);
          has_precision = matched;
        }
        if (i != inner.size() || !matched) {
          flags.clear();
          width_text.clear();
          precision_text.clear();
          has_precision = false;
        }
      }
      const long width = width_text.empty() ? 0 : std::stol(width_text);
      const long precision = precision_text.empty() ? 0 : std::stol(precision_text);
      const bool plus = flags.find('+') != std::string::npos;
      std::string p;
      switch (g) {
        case 'd':
        case 'i': {
          const double a = std::trunc(number_of(value));
          p = js_number::integer_digits(std::fabs(a));
          if (has_precision) p = pad_start(p, precision, '0');
          if (a < 0) {
            p = "-" + p;
          } else if (plus) {
            p = "+" + p;
          }
          break;
        }
        case 'u':
          p = js_number::integer_digits(std::fabs(std::trunc(number_of(value))));
          break;
        case 'c': {
          const double x = std::trunc(number_of(value));
          double m = std::fmod(std::isfinite(x) ? x : 0, 65536.0);
          if (m < 0) m += 65536.0;
          p = std::string(1, static_cast<char>(static_cast<unsigned char>(static_cast<long long>(m) & 0xFF)));
          break;
        }
        case 'x':
        case 'X': {
          const double a = std::trunc(number_of(value));
          const double u = a < 0 ? static_cast<double>(static_cast<std::uint32_t>(static_cast<long long>(a))) : a;
          std::ostringstream hex;
          hex << std::hex << static_cast<unsigned long long>(u);
          p = hex.str();
          if (has_precision) p = pad_start(p, precision, '0');
          if (g == 'X') p = to_upper(p);
          if (flags.find('#') != std::string::npos) p = std::string("0") + g + p;
          break;
        }
        case 'o': {
          const double a = std::trunc(number_of(value));
          std::ostringstream octal;
          octal << std::oct << static_cast<unsigned long long>(std::fabs(a));
          p = (a < 0 ? "-" : "") + octal.str();
          break;
        }
        case 'f':
        case 'F':
          p = js_number::to_fixed(number_of(value), has_precision ? static_cast<int>(precision) : 6);
          break;
        case 'e':
        case 'E':
          p = js_number::to_exponential(number_of(value), has_precision ? static_cast<int>(precision) : 6);
          if (g == 'E') p = to_upper(p);
          break;
        case 'g':
        case 'G':
          p = js_number::format_g(number_of(value), has_precision ? static_cast<int>(precision) : 6);
          if (g == 'G') p = to_upper(p);
          break;
        case 's':
          p = tostring_text(value);
          if (has_precision) p = p.substr(0, static_cast<std::size_t>(precision));
          break;
        case 'q': {
          const std::string text = is_string(value) ? std::get<std::string>(value) : tostring_text(value);
          p = "\"";
          for (const char ch : text) {
            const unsigned code = static_cast<unsigned char>(ch);
            if (ch == '"' || ch == '\\') {
              p += std::string("\\") + ch;
            } else if (ch == '\n') {
              p += "\\n";
            } else if (code == 0) {
              p += "\\0";
            } else if (code < 32 || code == 127) {
              p += "\\" + std::to_string(code);
            } else {
              p += ch;
            }
          }
          p += "\"";
          break;
        }
        default:
          throw LuaError(std::string("format: invalid option '%") + g + "'");
      }
      if (width > static_cast<long>(p.size())) {
        if (flags.find('-') != std::string::npos) {
          p.append(static_cast<std::size_t>(width) - p.size(), ' ');
        } else {
          const bool zero = flags.find('0') != std::string::npos && std::string("dioxXufFeEgG").find(g) != std::string::npos;
          p = pad_start(p, width, zero ? '0' : ' ');
        }
      }
      return p;
    };
    put(str, "format", native("format", [js_string, format_spec](Impl& impl, Values& args) -> Values {
      const std::string fmt = js_string(args, 0, "format");
      std::string out;
      std::size_t next = 1;
      std::size_t f = 0;
      const std::size_t len = fmt.size();
      while (f < len) {
        if (fmt[f] != '%') {
          out += fmt[f];
          f += 1;
          continue;
        }
        if (f + 1 < len && fmt[f + 1] == '%') {
          out += '%';
          f += 2;
          continue;
        }
        std::size_t h = f + 1;
        while (h < len && std::string("-+ #0").find(fmt[h]) != std::string::npos) h += 1;
        while (h < len && fmt[h] >= '0' && fmt[h] <= '9') h += 1;
        if (h < len && fmt[h] == '.') {
          h += 1;
          while (h < len && fmt[h] >= '0' && fmt[h] <= '9') h += 1;
        }
        const std::string spec = fmt.substr(f, std::min(h + 1, len) - f);
        out += format_spec(spec, arg(args, next));
        next += 1;
        f = h + 1;
      }
      (void)impl;
      return {V(out)};
    }));
    globals->set(V(std::string("string")), V(str));
  }

  // flow.js x(a, b): the __tostring metamethod, else the Lua text of the value. Addresses of tables
  // and functions come from a counter that starts at 4096 and grows by 48 per new object (flow.js En).
  std::string tostring_text(const V& v) {
    const V handler = metamethod(v, "__tostring");
    if (!is_nil(handler)) {
      const Values result = call(handler, {v});
      const V r = result.empty() ? V() : result[0];
      if (is_string(r)) return std::get<std::string>(r);
      if (is_number(r)) return number_text(std::get<double>(r));
      if (std::holds_alternative<bool>(r)) return std::get<bool>(r) ? "true" : "false";
      return "nil";
    }
    if (is_nil(v)) return "nil";
    if (std::holds_alternative<bool>(v)) return std::get<bool>(v) ? "true" : "false";
    if (is_number(v)) return number_text(std::get<double>(v));
    if (is_string(v)) return std::get<std::string>(v);
    const void* identity = as_table(v) ? static_cast<const void*>(as_table(v))
                                       : static_cast<const void*>(std::get<runtime::Function*>(v));
    auto found = addresses.find(identity);
    if (found == addresses.end()) {
      address_counter += 48;
      found = addresses.emplace(identity, address_counter).first;
    }
    std::ostringstream text;
    text << (as_table(v) ? "table" : "function") << ": 0x" << std::hex << found->second;
    return text.str();
  }

  // ----- stdlib subset ----------------------------------------------------------------------

  void install() {
    // flow.js setmetatable: a non-table is an error; nil clears the metatable; returns the table.
    natives.push_back(std::make_unique<NativeFunction>());
    NativeFunction* set = natives.back().get();
    set->name = "setmetatable";
    set->fn = [](Impl& impl, Values& args) -> Values {
      Table* t = as_table(args.empty() ? V() : args[0]);
      if (!t) throw LuaError("setmetatable: expected table");
      const V mt = args.size() > 1 ? args[1] : V();
      t->set_metatable(is_nil(mt) ? nullptr : as_table(mt));
      (void)impl;
      return {V(t)};
    };
    globals->set(V(std::string("setmetatable")), V(static_cast<runtime::Function*>(set)));

    // flow.js error: a string message gets the "deobf:0: " prefix unless the level is 0. The native
    // LuaError carries text only, so a non-string value is reported by its text.
    natives.push_back(std::make_unique<NativeFunction>());
    NativeFunction* err = natives.back().get();
    err->name = "error";
    err->fn = [](Impl&, Values& args) -> Values {
      const V message = args.empty() ? V() : args[0];
      double level = 1;
      if (args.size() > 1 && !is_nil(args[1])) {
        const std::optional<double> n = to_number(args[1]);
        level = n ? *n : std::nan("");
      }
      if (const std::string* text = std::get_if<std::string>(&message)) {
        if (level != 0) throw LuaError("deobf:0: " + *text);
        throw LuaError(*text);
      }
      throw LuaError(key_text(message));
    };
    globals->set(V(std::string("error")), V(static_cast<runtime::Function*>(err)));

    // flow.js pcall: calls the function in protected mode. A limit error is rethrown; any other
    // error is counted in `swallows` and returned as (false, message).
    natives.push_back(std::make_unique<NativeFunction>());
    NativeFunction* pc = natives.back().get();
    pc->name = "pcall";
    pc->fn = [](Impl& impl, Values& args) -> Values {
      const V fn = args.empty() ? V() : args[0];
      Values rest(args.size() > 1 ? args.begin() + 1 : args.end(), args.end());
      try {
        Values out{V(true)};
        for (const V& value : impl.call(fn, rest)) out.push_back(value);
        return out;
      } catch (const LuaLimitError&) {
        throw;
      } catch (const SandboxError&) {
        throw;
      } catch (const LuaError& error) {
        impl.swallow_count += 1;
        return {V(false), V(std::string(error.what()))};
      }
    };
    globals->set(V(std::string("pcall")), V(static_cast<runtime::Function*>(pc)));

    // flow.js xpcall: like pcall, but the message goes to the handler (args[1]) and its results follow false.
    natives.push_back(std::make_unique<NativeFunction>());
    NativeFunction* xpc = natives.back().get();
    xpc->name = "xpcall";
    xpc->fn = [](Impl& impl, Values& args) -> Values {
      const V fn = args.empty() ? V() : args[0];
      const V handler = args.size() > 1 ? args[1] : V();
      Values rest(args.size() > 2 ? args.begin() + 2 : args.end(), args.end());
      try {
        Values out{V(true)};
        for (const V& value : impl.call(fn, rest)) out.push_back(value);
        return out;
      } catch (const LuaLimitError&) {
        throw;
      } catch (const SandboxError&) {
        throw;
      } catch (const LuaError& error) {
        impl.swallow_count += 1;
        Values out{V(false)};
        for (const V& value : impl.call(handler, {V(std::string(error.what()))})) out.push_back(value);
        return out;
      }
    };
    globals->set(V(std::string("xpcall")), V(static_cast<runtime::Function*>(xpc)));
    install_libraries();
  }

  // ----- control ----------------------------------------------------------------------------

  void tick(long amount = 1) {
    steps += amount;
    if (options.step_limit && steps > options.step_limit) {
      throw LuaLimitError("step limit exceeded (" + std::to_string(options.step_limit) + ")");
    }
  }

  // flow.js metamethod(): the metamethod of a table's metatable, or nil.
  V metamethod(const V& value, const char* name) {
    Table* t = as_table(value);
    if (!t || !t->metatable) return V();
    return t->metatable->get(V(std::string(name)));
  }

  // flow.js `a || b` over two metamethod lookups.
  V metamethod_either(const V& a, const V& b, const char* name) {
    V found = metamethod(a, name);
    if (js_truthy(found)) return found;
    return metamethod(b, name);
  }

  Values call(const V& fn, Values args) {
    if (NativeFunction* native = as_native(fn)) {
      tick();
      return native->fn(*this, args);
    }
    if (LuaFunction* lua = as_lua(fn)) {
      if (depth >= options.call_depth) throw LuaError("stack overflow");
      depth += 1;
      struct Leave {
        int& counter;
        ~Leave() { counter -= 1; }
      } leave{depth};
      return invoke(*lua, args);
    }
    const V handler = metamethod(fn, "__call");
    if (js_truthy(handler)) {
      args.insert(args.begin(), fn);
      return call(handler, args);
    }
    if (options.lenient && is_nil(fn)) return {};
    throw LuaError("cannot call " + type_name(fn));
  }

  Values invoke(const LuaFunction& fn, const Values& args) {
    Scope* scope = new_scope(fn.closure);
    const std::vector<S>& params = *fn.params;
    for (std::size_t i = 0; i < params.size(); ++i) {
      declare(scope, params[i], i < args.size() ? args[i] : V());
    }
    Frame* frame = new_frame();
    if (fn.vararg && args.size() > params.size()) {
      frame->varargs.assign(args.begin() + static_cast<std::ptrdiff_t>(params.size()), args.end());
    }
    scope->frame = frame;
    Signal signal = z(*fn.body, scope);
    return signal.flow == Flow::Return ? signal.values : Values{};
  }

  // flow.js z(): a block runs in a new scope.
  Signal z(const JN& block, Scope* scope) { return pe(block.list, new_scope(scope)); }

  // flow.js pe(): statements in order; the first signal leaves the list.
  Signal pe(const std::vector<NP>& statements, Scope* scope) {
    for (const NP& statement : statements) {
      Signal signal = Bn(*statement, scope);
      if (signal.flow != Flow::None) return signal;
    }
    return {};
  }

  Signal Bn(const JN& s, Scope* scope) {
    tick();
    switch (s.kind) {
      case JK::LocalDeclaration: {
        if (s.names.size() == 1 && s.list.size() <= 1) {
          declare(scope, s.names[0], s.list.empty() ? V() : firstValue(*s.list[0], scope));
          return {};
        }
        Values values = G(s.list, scope, static_cast<long>(s.names.size()));
        for (std::size_t d = 0; d < s.names.size(); ++d) declare(scope, s.names[d], values[d]);
        return {};
      }
      case JK::LocalFunction: {
        Cell* cell = declare(scope, s.str, V());
        cell->value = make_function(*s.a, scope, utf8(s.str));
        return {};
      }
      case JK::FunctionDeclaration: {
        V fn = make_function(*s.b, scope, "declared");
        assign(*s.a, fn, scope);
        return {};
      }
      case JK::Assignment: {
        if (s.list.size() == 1 && s.list2.size() == 1) {
          assign(*s.list[0], firstValue(*s.list2[0], scope), scope);
          return {};
        }
        Values values = G(s.list2, scope, static_cast<long>(s.list.size()));
        std::vector<Ref> refs;
        for (const NP& target : s.list) refs.push_back(reference(*target, scope));
        for (std::size_t i = refs.size(); i-- > 0;) store(refs[i], values[i]);
        return {};
      }
      case JK::CallStatement:
        ie(*s.a, scope);
        return {};
      case JK::Return:
        return Signal{Flow::Return, G(s.list, scope, -1)};
      case JK::Break:
        return Signal{Flow::Break, {}};
      case JK::Continue:
        return Signal{Flow::Continue, {}};
      case JK::Do:
        return z(*s.a, scope);
      case JK::If:
        return mr(s, scope);
      case JK::While:
        return wr(s, scope);
      case JK::Repeat:
        return yr(s, scope);
      case JK::NumericFor:
        return vr(s, scope);
      case JK::GenericFor:
        return xr(s, scope);
      default:
        throw LuaError("unsupported statement");
    }
  }

  V make_function(const JN& node, Scope* scope, const std::string& name) {
    LuaFunction* fn = new_lua_function(node.a.get(), &node.names, node.w, scope, name);
    fn->node = &node;
    return V(static_cast<runtime::Function*>(fn));
  }

  Signal mr(const JN& s, Scope* scope) {
    if (lua_truthy(eval(*s.a, scope))) return z(*s.b, scope);
    for (const auto& clause : s.elifs) {
      if (lua_truthy(eval(*clause.first, scope))) return z(*clause.second, scope);
    }
    if (s.els) return z(*s.els, scope);
    return {};
  }

  // Loop bodies: a break stops the loop, a return leaves it, anything else continues.
  // Returns true when the loop must stop; `out` is then the result of the loop.
  static bool loop_stops(const Signal& body, Signal& out) {
    if (body.flow == Flow::Break) {
      out = Signal{};
      return true;
    }
    if (body.flow == Flow::Return) {
      out = body;
      return true;
    }
    return false;
  }

  Signal wr(const JN& s, Scope* scope) {
    for (;;) {
      tick();
      if (!lua_truthy(eval(*s.a, scope))) return {};
      Signal out;
      if (loop_stops(z(*s.b, scope), out)) return out;
    }
  }

  Signal yr(const JN& s, Scope* scope) {
    for (;;) {
      tick();
      Scope* d = new_scope(scope);
      Signal out;
      if (loop_stops(pe(s.a->list, d), out)) return out;
      if (lua_truthy(eval(*s.b, d))) return {};
    }
  }

  Signal vr(const JN& s, Scope* scope) {
    const std::optional<double> start = to_number(eval(*s.a, scope));
    const std::optional<double> limit = to_number(eval(*s.b, scope));
    const std::optional<double> step = s.c ? to_number(eval(*s.c, scope)) : std::optional<double>(1);
    if (!start || !limit || !step) throw LuaError("'for' bounds must be numbers");
    const double f = *limit;
    const double g = *step;
    for (double d = *start; g > 0 ? d <= f : d >= f; d += g) {
      tick();
      Scope* e = new_scope(scope);
      declare(e, s.str, V(d));
      Signal out;
      if (loop_stops(pe(s.d->list, e), out)) return out;
    }
    return {};
  }

  Signal xr(const JN& s, Scope* scope) {
    Values values = G(s.list, scope, 3);
    V iterator = values[0];
    V state = values[1];
    V control = values[2];
    for (;;) {
      tick();
      Values d = call(iterator, {state, control});
      const V first_value = first(d);
      if (is_nil(first_value)) return {};
      control = first_value;
      Scope* h = new_scope(scope);
      for (std::size_t i = 0; i < s.names.size(); ++i) {
        declare(h, s.names[i], i < d.size() ? d[i] : V());
      }
      Signal out;
      if (loop_stops(pe(s.a->list, h), out)) return out;
    }
  }

  Ref reference(const JN& target, Scope* scope) {
    if (target.kind == JK::Name) {
      Cell* cell = lookup(scope, target.str);
      if (cell) return Ref{cell, V(), V()};
      return Ref{nullptr, V(static_cast<Table*>(globals)), V(utf8(target.str))};
    }
    if (target.kind == JK::Index) {
      V base = eval(*target.a, scope);
      V key = eval(*target.b, scope);
      return Ref{nullptr, base, key};
    }
    throw LuaError("invalid assignment target");
  }

  void store(const Ref& ref, const V& value) {
    if (ref.cell) {
      runtime::touch(ref.cell->stamp, ref.cell, std::nullopt);
      ref.cell->value = value;
      return;
    }
    setindex(ref.base, ref.key, value);
  }

  void assign(const JN& target, const V& value, Scope* scope) {
    if (target.kind == JK::Name) {
      Cell* cell = lookup(scope, target.str);
      if (cell) {
        runtime::touch(cell->stamp, cell, std::nullopt);
        cell->value = value;
        return;
      }
      setindex(V(static_cast<Table*>(globals)), V(utf8(target.str)), value);
      return;
    }
    if (target.kind == JK::Index) {
      V base = eval(*target.a, scope);
      V key = eval(*target.b, scope);
      setindex(base, key, value);
      return;
    }
    throw LuaError("invalid assignment target");
  }

  V firstValue(const JN& expression, Scope* scope) {
    switch (expression.kind) {
      case JK::Call:
      case JK::MethodCall:
      case JK::Vararg:
        return first(ie(expression, scope));
      default:
        return eval(expression, scope);
    }
  }

  // flow.js G(): the values of an expression list, adjusted to `count` when count >= 0.
  Values G(const std::vector<NP>& expressions, Scope* scope, long count) {
    const std::size_t length = expressions.size();
    if (count < 0 && length == 1 && expressions[0]->kind != JK::Call && expressions[0]->kind != JK::MethodCall) {
      return ie(*expressions[0], scope);
    }
    Values values;
    for (std::size_t i = 0; i < length; ++i) {
      const JN& expression = *expressions[i];
      const bool multi = expression.kind == JK::Call || expression.kind == JK::MethodCall || expression.kind == JK::Vararg;
      if (i == length - 1 && multi) {
        for (V& value : ie(expression, scope)) values.push_back(std::move(value));
      } else {
        values.push_back(eval(expression, scope));
      }
    }
    if (count >= 0) values.resize(static_cast<std::size_t>(count));
    return values;
  }

  Values ie(const JN& e, Scope* scope) {
    switch (e.kind) {
      case JK::Call: {
        V callee = eval(*e.a, scope);
        return call(callee, G(e.list, scope, -1));
      }
      case JK::MethodCall: {
        V receiver = eval(*e.a, scope);
        V method = index(receiver, V(utf8(e.str)));
        Values args{receiver};
        for (V& value : G(e.list, scope, -1)) args.push_back(std::move(value));
        return call(method, args);
      }
      case JK::Vararg:
        return scope->frame ? scope->frame->varargs : Values{};
      default:
        return {eval(e, scope)};
    }
  }

  V eval(const JN& e, Scope* scope) {
    tick();
    switch (e.kind) {
      case JK::Nil:
        return V();
      case JK::True:
        return V(true);
      case JK::False:
        return V(false);
      case JK::Number:
        return V(e.num);
      case JK::String:
        return V(utf8(e.str));
      case JK::Vararg:
        return first(ie(e, scope));
      case JK::Name: {
        Cell* cell = lookup(scope, e.str);
        return cell ? cell->value : index(V(static_cast<Table*>(globals)), V(utf8(e.str)));
      }
      case JK::Paren:
        return eval(*e.a, scope);
      case JK::Function:
        return make_function(e, scope, "");
      case JK::Index: {
        V base = eval(*e.a, scope);
        V key = eval(*e.b, scope);
        return index(base, key);
      }
      case JK::Call:
      case JK::MethodCall:
        return first(ie(e, scope));
      case JK::Table:
        return table_constructor(e, scope);
      case JK::Unary:
        return unary(e, scope);
      case JK::Binary:
        return binary(e, scope);
      default:
        throw LuaError("unsupported expression");
    }
  }

  V table_constructor(const JN& e, Scope* scope) {
    Table* t = new_table();
    double d = 1;
    for (std::size_t idx = 0; idx < e.list.size(); ++idx) {
      const JN& entry = *e.list[idx];
      if (entry.ekey) {
        V key = eval(*entry.a, scope);
        V value = eval(*entry.b, scope);
        // flow.js stores a nil key in a constructor (no check); setindex below does check.
        t->set(key, value);
        continue;
      }
      if (idx == e.list.size() - 1) {
        for (const V& value : ie(*entry.b, scope)) {
          t->set(V(d), value);
          d += 1;
        }
      } else {
        t->set(V(d), eval(*entry.b, scope));
        d += 1;
      }
    }
    return V(t);
  }

  V unary(const JN& e, Scope* scope) {
    V operand = eval(*e.a, scope);
    const std::string op = utf8(e.str);
    if (op == "-") return negate(operand);
    if (op == "not") return V(!lua_truthy(operand));
    if (op == "#") return length(operand);
    throw LuaError("unknown unary operator '" + op + "'");
  }

  V negate(const V& value) {
    if (const std::optional<double> n = to_number(value)) return V(-*n);
    const V handler = metamethod(value, "__unm");
    if (js_truthy(handler)) return first(call(handler, {value, value}));
    throw LuaError("cannot perform arithmetic (-) on " + type_name(value));
  }

  V length(const V& value) {
    if (is_string(value)) return V(static_cast<double>(std::get<std::string>(value).size()));
    const V handler = metamethod(value, "__len");
    if (js_truthy(handler)) return first(call(handler, {value}));
    if (Table* t = as_table(value)) return V(static_cast<double>(t->length()));
    throw LuaError("cannot perform get length of " + type_name(value));
  }

  V binary(const JN& e, Scope* scope) {
    const std::string op = utf8(e.str);
    if (op == "and") {
      V left = eval(*e.a, scope);
      return lua_truthy(left) ? eval(*e.b, scope) : left;
    }
    if (op == "or") {
      V left = eval(*e.a, scope);
      return lua_truthy(left) ? left : eval(*e.b, scope);
    }
    V left = eval(*e.a, scope);
    V right = eval(*e.b, scope);
    if (op == "..") return concat(left, right);
    if (op == "==") return V(equals(left, right));
    if (op == "~=") return V(!equals(left, right));
    if (op == "<") return V(less(left, right));
    if (op == ">") return V(less(right, left));
    if (op == "<=") return V(less_equal(left, right));
    if (op == ">=") return V(less_equal(right, left));
    return arith(op, left, right);
  }

  V arith(const std::string& op, const V& a, const V& b) {
    const std::optional<double> x = to_number(a);
    const std::optional<double> y = to_number(b);
    if (!x || !y) {
      static const std::map<std::string, std::string> names = {
          {"+", "__add"}, {"-", "__sub"}, {"*", "__mul"}, {"/", "__div"}, {"%", "__mod"}, {"^", "__pow"}};
      const auto named = names.find(op);
      const V handler = named == names.end() ? V() : metamethod_either(a, b, named->second.c_str());
      if (js_truthy(handler)) return first(call(handler, {a, b}));
      const V bad = !x ? a : b;
      throw LuaError("cannot perform arithmetic (" + op + ") on " + type_name(bad));
    }
    const double f = *x;
    const double g = *y;
    if (op == "+") return V(f + g);
    if (op == "-") return V(f - g);
    if (op == "*") return V(f * g);
    if (op == "/") return V(f / g);
    if (op == "%") return V(f - std::floor(f / g) * g);
    if (op == "^") return V(std::pow(f, g));
    if (op == "//") return V(std::floor(f / g));
    throw LuaError("unknown operator '" + op + "'");
  }

  V concat(const V& b, const V& c) {
    const bool left_text = is_string(b) || is_number(b);
    if (left_text && (is_string(c) || is_number(c))) {
      const std::string l = is_number(b) ? number_text(std::get<double>(b)) : std::get<std::string>(b);
      const std::string r = is_number(c) ? number_text(std::get<double>(c)) : std::get<std::string>(c);
      return V(l + r);
    }
    const V handler = metamethod_either(b, c, "__concat");
    if (js_truthy(handler)) return first(call(handler, {b, c}));
    throw LuaError("cannot perform concatenation on " + type_name(left_text ? c : b));
  }

  bool equals(const V& b, const V& c) {
    if (raw_equal(b, c)) return true;
    if (type_name(b) != type_name(c)) return false;
    if (!as_table(b) && type_name(b) != "userdata") return false;
    V handler = metamethod(b, "__eq");
    if (!js_truthy(handler)) handler = metamethod(c, "__eq");
    if (!js_truthy(handler)) return false;
    return lua_truthy(first(call(handler, {b, c})));
  }

  static bool both_numbers_or_strings(const V& b, const V& c) {
    return (is_number(b) && is_number(c)) || (is_string(b) && is_string(c));
  }

  bool less(const V& b, const V& c) {
    if (both_numbers_or_strings(b, c)) {
      if (is_number(b)) return std::get<double>(b) < std::get<double>(c);
      return std::get<std::string>(b) < std::get<std::string>(c);
    }
    const V handler = metamethod_either(b, c, "__lt");
    if (js_truthy(handler)) return lua_truthy(first(call(handler, {b, c})));
    throw LuaError("cannot compare " + type_name(b) + " with " + type_name(c));
  }

  bool less_equal(const V& b, const V& c) {
    if (both_numbers_or_strings(b, c)) {
      if (is_number(b)) return std::get<double>(b) <= std::get<double>(c);
      return std::get<std::string>(b) <= std::get<std::string>(c);
    }
    const V handler = metamethod_either(b, c, "__le");
    if (js_truthy(handler)) return lua_truthy(first(call(handler, {b, c})));
    const V lt = metamethod_either(b, c, "__lt");
    if (js_truthy(lt)) return !lua_truthy(first(call(lt, {c, b})));
    throw LuaError("cannot compare " + type_name(b) + " with " + type_name(c));
  }

  // flow.js index() (v).
  V index(const V& base, const V& key) {
    if (Table* t = as_table(base)) {
      const V found = t->get(key);
      if (!is_nil(found)) return found;
    }
    const V handler = metamethod(base, "__index");
    if (js_truthy(handler)) {
      if (is_function_value(handler)) return first(call(handler, {base, key}));
      return index(handler, key);
    }
    if (as_table(base)) return V();
    throw LuaError("cannot perform index (key '" + key_text(key) + "') on " + type_name(base));
  }

  // flow.js setindex() (w).
  void setindex(const V& base, const V& key, const V& value) {
    if (Table* t = as_table(base)) {
      if (is_nil(t->get(key))) {
        const V handler = metamethod(base, "__newindex");
        if (js_truthy(handler)) {
          if (is_function_value(handler)) {
            call(handler, {base, key, value});
          } else {
            setindex(handler, key, value);
          }
          return;
        }
      }
      if (is_nil(key)) throw LuaError("table index is nil");
      if (const double* d = std::get_if<double>(&key)) {
        if (std::isnan(*d)) throw LuaError("table index is NaN");
      }
      t->set(key, value);
      return;
    }
    const V handler = metamethod(base, "__newindex");
    if (!js_truthy(handler)) {
      throw LuaError("cannot perform index (key '" + key_text(key) + "') on " + type_name(base));
    }
    if (is_function_value(handler)) {
      call(handler, {base, key, value});
    } else {
      setindex(handler, key, value);
    }
  }
};

Machine::Machine(Options options) : impl_(std::make_unique<Impl>(options)) {}

Machine::~Machine() = default;

long Machine::steps() const { return impl_->steps; }

runtime::Value Machine::closure(const JN& function) {
  Scope* scope = impl_->new_scope(nullptr);
  scope->frame = impl_->root->frame;
  return impl_->make_function(function, scope, "");
}

std::vector<runtime::Value> Machine::call(const runtime::Value& fn, const std::vector<runtime::Value>& args) {
  return impl_->call(fn, args);
}

runtime::Table* Machine::new_table() { return impl_->new_table(); }

Machine::Outcome Machine::exec_root(const js::JN& statement) {
  Signal signal = impl_->Bn(statement, impl_->root);
  switch (signal.flow) {
    case Flow::None: return {"none", {}};
    case Flow::Break: return {"break", {}};
    case Flow::Continue: return {"continue", {}};
    case Flow::Return: return {"return", signal.values};
  }
  return {"none", {}};
}

runtime::Value Machine::root_value(const std::string& name) {
  Cell* cell = impl_->lookup(impl_->root, S(name.begin(), name.end()));
  return cell ? cell->value : V();
}

long Machine::swallows() const { return impl_->swallow_count; }

runtime::Table* Machine::globals_table() { return impl_->globals; }
long Machine::step_limit() const { return impl_->options.step_limit; }
void Machine::set_steps(long value) { impl_->steps = value; }

runtime::Cell* Machine::root_cell(const std::string& name) {
  return impl_->lookup(impl_->root, S(name.begin(), name.end()));
}

runtime::Value Machine::function_value(const js::JN& function) {
  return impl_->make_function(function, impl_->root, "");
}

const js::JN* Machine::function_node(const runtime::Value& value) {
  const runtime::Function* fn = nullptr;
  if (const auto* f = std::get_if<runtime::Function*>(&value)) fn = *f;
  if (!fn) return nullptr;
  if (const auto* lua = dynamic_cast<const LuaFunction*>(fn)) return lua->node;
  return nullptr;
}

bool Machine::is_callable(const runtime::Value& value) {
  return std::holds_alternative<runtime::Function*>(value);
}

runtime::Value Machine::index_value(const runtime::Value& base, const runtime::Value& key) {
  return impl_->index(base, key);
}
runtime::Value Machine::arith_value(const std::string& op, const runtime::Value& a, const runtime::Value& b) {
  return impl_->arith(op, a, b);
}
runtime::Value Machine::concat_value(const runtime::Value& b, const runtime::Value& c) {
  return impl_->concat(b, c);
}
bool Machine::equals_value(const runtime::Value& b, const runtime::Value& c) { return impl_->equals(b, c); }
bool Machine::less_value(const runtime::Value& b, const runtime::Value& c) { return impl_->less(b, c); }
bool Machine::less_equal_value(const runtime::Value& b, const runtime::Value& c) {
  return impl_->less_equal(b, c);
}
runtime::Value Machine::negate_value(const runtime::Value& value) { return impl_->negate(value); }
runtime::Value Machine::length_value(const runtime::Value& value) { return impl_->length(value); }

void Machine::install_sandbox() {
  static const std::vector<std::string> names = {
      "string", "table", "math", "bit", "bit32", "utf8", "type", "tostring", "tonumber", "select",
      "unpack", "ipairs", "pairs", "next", "rawget", "rawset", "rawequal", "rawlen", "setmetatable",
      "getmetatable", "assert", "pcall", "_VERSION", "_ENV"};
  Impl& impl = *impl_;
  runtime::Table* env = impl.new_table();
  for (const std::string& name : names) {
    const V value = impl.globals->get(V(name));
    if (!is_nil(value)) env->set(V(name), value);
  }
  runtime::Table* meta = impl.new_table();
  impl.natives.push_back(std::make_unique<NativeFunction>());
  NativeFunction* guard = impl.natives.back().get();
  guard->name = "__index";
  guard->fn = [](Impl&, Values& args) -> Values {
    const std::string key = args.size() > 1 ? key_text(args[1]) : std::string("nil");
    throw SandboxError("unknown global '" + key + "'");
  };
  meta->set(V(std::string("__index")), V(static_cast<runtime::Function*>(guard)));
  env->set_metatable(meta);
  impl.globals->set(V(std::string("_ENV")), V(static_cast<runtime::Table*>(env)));
}

Values Machine::run(const JN& chunk, const Values& args) {
  impl_->param_lists.push_back(std::make_unique<std::vector<S>>());
  LuaFunction* fn = impl_->new_lua_function(&chunk, impl_->param_lists.back().get(), true, impl_->root, "main chunk");
  return impl_->call(V(static_cast<runtime::Function*>(fn)), args);
}

}  // namespace evaluator
}  // namespace prometheus
