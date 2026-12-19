#include "interpreter.hpp"

#include "resolver.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <utility>

namespace prometheus {
namespace {
RuntimeValue nil_value() { RuntimeValue v; v.kind = RuntimeValue::Kind::nil; return v; }
RuntimeValue bool_value(bool b) { RuntimeValue v; v.kind = RuntimeValue::Kind::boolean; v.boolean = b; return v; }
RuntimeValue number_value(double n) { RuntimeValue v; v.kind = RuntimeValue::Kind::number; v.number = n; return v; }
RuntimeValue string_value(std::u16string s) { RuntimeValue v; v.kind = RuntimeValue::Kind::string; v.string = std::move(s); return v; }
RuntimeValue table_value() { RuntimeValue v; v.kind = RuntimeValue::Kind::table; v.object = std::make_shared<RuntimeValue::Object>(); return v; }
RuntimeValue unknown_value() { return {}; }
struct ReturnSignal { std::vector<RuntimeValue> values; };
struct LimitError : std::runtime_error { using std::runtime_error::runtime_error; };
struct BreakSignal {};
struct ContinueSignal {};

class Interpreter {
 public:
  Interpreter(Node& root, RuntimeOptions options) : root_(root), options_(std::move(options)) {
    auto resolution = resolve(root_);
    cells_.resize(resolution.bindings.size());
    globals_ = options_.globals;
  }
  ExecutionResult run() {
    Node* body = &root_;
    if (root_.kind == NodeKind::chunk && !root_.children.empty()) body = root_.children.front().get();
    try { if (body->kind == NodeKind::block) execute_block(*body); else execute_statement(*body); }
    catch (const ReturnSignal& ret) { returns_ = ret.values; }
    return {std::move(returns_), std::move(globals_), steps_};
  }
 private:
  Node& root_;
  RuntimeOptions options_;
  std::vector<std::shared_ptr<RuntimeValue>> cells_;
  std::unordered_map<std::u16string, RuntimeValue> globals_;
  std::vector<RuntimeValue> returns_;
  std::vector<RuntimeValue> varargs_;
  std::size_t steps_ = 0;
  std::size_t call_depth_ = 0;
  void tick() {
    if (++steps_ > options_.step_limit) throw LimitError("execution step limit exceeded");
  }
  static bool truth(const RuntimeValue& value) {
    return value.kind != RuntimeValue::Kind::nil && value.kind != RuntimeValue::Kind::unknown &&
      !(value.kind == RuntimeValue::Kind::boolean && !value.boolean);
  }
  static std::u16string number_string(double number) {
    if (number == 0) return u"0";
    char buffer[64]; auto result = std::to_chars(buffer, buffer + sizeof(buffer), number, std::chars_format::general, 15);
    std::u16string out;
    if (result.ec == std::errc{}) for (auto p = buffer; p != result.ptr; ++p) out.push_back(static_cast<unsigned char>(*p));
    return out;
  }
  static std::u16string stringify(const RuntimeValue& value) {
    switch (value.kind) {
      case RuntimeValue::Kind::nil: return u"nil";
      case RuntimeValue::Kind::boolean: return value.boolean ? u"true" : u"false";
      case RuntimeValue::Kind::number: return number_string(value.number);
      case RuntimeValue::Kind::string: return value.string;
      case RuntimeValue::Kind::table: return u"table";
      case RuntimeValue::Kind::function: return u"function";
      case RuntimeValue::Kind::builtin: return u"function";
      default: return u"unknown";
    }
  }
  static RuntimeValue string_literal(const Node& node) {
    if (node.text.size() >= 4 && node.text[0] == u'[') {
      std::size_t open = 1; while (open < node.text.size() && node.text[open] == u'=') ++open;
      if (open + 1 < node.text.size()) return string_value(node.text.substr(open + 1, node.text.size() - (open + 1) * 2));
    }
    if (node.text.size() < 2) return string_value(node.text);
    std::u16string result;
    for (std::size_t i = 1; i + 1 < node.text.size(); ++i) {
      auto c = node.text[i];
      if (c == u'\\' && i + 2 < node.text.size()) {
        c = node.text[++i];
        if (c == u'n') c = u'\n'; else if (c == u'r') c = u'\r'; else if (c == u't') c = u'\t';
      }
      result.push_back(c);
    }
    return string_value(std::move(result));
  }
  static RuntimeValue numeric_literal(const Node& node) {
    std::string text;
    for (auto c : node.text) { if (c > 0x7f) return unknown_value(); text.push_back(static_cast<char>(c)); }
    char* end = nullptr; const auto number = std::strtod(text.c_str(), &end);
    if (!end || end == text.c_str() || *end || !std::isfinite(number)) return unknown_value();
    return number_value(number);
  }
  static RuntimeValue builtin(std::u16string name) {
    RuntimeValue value; value.kind = RuntimeValue::Kind::builtin; value.string = std::move(name); return value;
  }
  static RuntimeValue library(std::initializer_list<std::pair<const std::u16string, RuntimeValue>> values) {
    auto result = table_value();
    for (const auto& item : values) result.object->fields[item.first] = item.second;
    return result;
  }
  RuntimeValue read_name(const Node& node) {
    if (node.binding_id < cells_.size()) return cells_[node.binding_id] ? *cells_[node.binding_id] : nil_value();
    const auto found = globals_.find(node.text);
    if (found != globals_.end()) return found->second;
    if (node.text == u"table") return library({
      {u"insert", builtin(u"table.insert")}, {u"remove", builtin(u"table.remove")},
      {u"concat", builtin(u"table.concat")}, {u"unpack", builtin(u"table.unpack")},
      {u"sort", builtin(u"table.sort")}, {u"clear", builtin(u"table.clear")},
      {u"find", builtin(u"table.find")}, {u"create", builtin(u"table.create")}
    });
    if (node.text == u"string") return library({
      {u"len", builtin(u"string.len")}, {u"sub", builtin(u"string.sub")},
      {u"lower", builtin(u"string.lower")}, {u"upper", builtin(u"string.upper")},
      {u"reverse", builtin(u"string.reverse")}, {u"rep", builtin(u"string.rep")},
      {u"byte", builtin(u"string.byte")}, {u"char", builtin(u"string.char")},
      {u"find", builtin(u"string.find")}, {u"match", builtin(u"string.match")}
    });
    if (node.text == u"bit32") return library({
      {u"band", builtin(u"bit32.band")}, {u"bor", builtin(u"bit32.bor")},
      {u"bxor", builtin(u"bit32.bxor")}, {u"bnot", builtin(u"bit32.bnot")},
      {u"btest", builtin(u"bit32.btest")}, {u"lshift", builtin(u"bit32.lshift")},
      {u"rshift", builtin(u"bit32.rshift")}, {u"arshift", builtin(u"bit32.arshift")},
      {u"lrotate", builtin(u"bit32.lrotate")}, {u"rrotate", builtin(u"bit32.rrotate")},
      {u"extract", builtin(u"bit32.extract")}, {u"replace", builtin(u"bit32.replace")}
    });
    if (node.text == u"math") return library({
      {u"abs", builtin(u"math.abs")}, {u"floor", builtin(u"math.floor")},
      {u"ceil", builtin(u"math.ceil")}, {u"sqrt", builtin(u"math.sqrt")},
      {u"sin", builtin(u"math.sin")}, {u"cos", builtin(u"math.cos")},
      {u"tan", builtin(u"math.tan")}, {u"min", builtin(u"math.min")},
      {u"max", builtin(u"math.max")}, {u"huge", number_value(std::numeric_limits<double>::infinity())},
      {u"pi", number_value(3.14159265358979323846)}
    });
    if (node.text == u"print" || node.text == u"warn" || node.text == u"type" || node.text == u"tostring" || node.text == u"tonumber" || node.text == u"assert" || node.text == u"ipairs" || node.text == u"pairs" || node.text == u"error" || node.text == u"pcall" || node.text == u"select" || node.text == u"unpack" || node.text == u"setmetatable" || node.text == u"getmetatable" || node.text == u"rawget" || node.text == u"rawset")
      return builtin(node.text);
    return nil_value();
  }
  RuntimeValue raw_index(const RuntimeValue& base, const RuntimeValue& key) const {
    if (base.kind != RuntimeValue::Kind::table || !base.object) return nil_value();
    if (key.kind == RuntimeValue::Kind::number && key.number >= 1 && key.number <= base.object->array.size() && std::floor(key.number) == key.number)
      return base.object->array[static_cast<std::size_t>(key.number - 1)];
    const auto found = base.object->fields.find(stringify(key));
    return found == base.object->fields.end() ? nil_value() : found->second;
  }
  void raw_assign(const RuntimeValue& base, const RuntimeValue& key, RuntimeValue value) {
    if (base.kind != RuntimeValue::Kind::table || !base.object) throw std::runtime_error("attempt to index a non-table value");
    if (key.kind == RuntimeValue::Kind::number && key.number >= 1 && key.number <= 100000 && std::floor(key.number) == key.number) {
      const auto at = static_cast<std::size_t>(key.number);
      if (base.object->array.size() < at) base.object->array.resize(at, nil_value());
      base.object->array[at - 1] = std::move(value);
    } else {
      const auto name = stringify(key);
      if (value.kind == RuntimeValue::Kind::nil) base.object->fields.erase(name);
      else base.object->fields[name] = std::move(value);
    }
  }
  RuntimeValue index(const RuntimeValue& base, const RuntimeValue& key, unsigned depth = 0) {
    if (base.kind == RuntimeValue::Kind::table && base.object) {
      auto found = raw_index(base, key);
      if (found.kind != RuntimeValue::Kind::nil || !base.object->metatable || depth > 64) return found;
      const auto method = base.object->metatable->fields.find(u"__index");
      if (method == base.object->metatable->fields.end()) return nil_value();
      if (method->second.kind == RuntimeValue::Kind::table) return index(method->second, key, depth + 1);
      if (method->second.kind == RuntimeValue::Kind::function) {
        const auto values = invoke(*method->second.function, {base, key});
        return values.empty() ? nil_value() : values.front();
      }
      return nil_value();
    }
    if (base.kind == RuntimeValue::Kind::string && key.kind == RuntimeValue::Kind::number && key.number >= 1 && key.number <= base.string.size())
      return string_value(std::u16string(1, base.string[static_cast<std::size_t>(key.number - 1)]));
    return nil_value();
  }
  void assign_index(const RuntimeValue& base, const RuntimeValue& key, RuntimeValue value, unsigned depth = 0) {
    if (base.kind != RuntimeValue::Kind::table || !base.object) throw std::runtime_error("attempt to index a non-table value");
    const auto current = raw_index(base, key);
    if (current.kind != RuntimeValue::Kind::nil || !base.object->metatable || depth > 64) {
      raw_assign(base, key, std::move(value));
      return;
    }
    const auto method = base.object->metatable->fields.find(u"__newindex");
    if (method == base.object->metatable->fields.end()) { raw_assign(base, key, std::move(value)); return; }
    if (method->second.kind == RuntimeValue::Kind::table) { assign_index(method->second, key, std::move(value), depth + 1); return; }
    if (method->second.kind == RuntimeValue::Kind::function) {
      (void)invoke(*method->second.function, {base, key, value});
      return;
    }
    raw_assign(base, key, std::move(value));
  }
  RuntimeValue expression(const Node& node) {
    tick();
    switch (node.kind) {
      case NodeKind::nil_literal: return nil_value();
      case NodeKind::bool_literal: return bool_value(node.text == u"true");
      case NodeKind::number: return numeric_literal(node);
      case NodeKind::string_literal: return string_literal(node);
      case NodeKind::name: return read_name(node);
      case NodeKind::vararg: return varargs_.empty() ? nil_value() : varargs_.front();
      case NodeKind::paren: case NodeKind::type_cast: return node.children.empty() ? nil_value() : expression(*node.children[0]);
      case NodeKind::function_expr: {
        RuntimeValue result; result.kind = RuntimeValue::Kind::function;
        result.function = std::make_shared<RuntimeValue::Closure>();
        result.function->function_node = const_cast<Node*>(&node);
        result.function->captured = cells_;
        return result;
      }
      case NodeKind::table: {
        auto table = table_value();
        for (std::size_t i = 0; i < node.children.size(); ++i) {
          const auto& field = node.children[i];
          if (field->kind == NodeKind::array_field) {
            if (i + 1 == node.children.size()) {
              auto values = expression_values(*field->children[0]);
              table.object->array.insert(table.object->array.end(), values.begin(), values.end());
            } else table.object->array.push_back(expression(*field->children[0]));
          } else if (field->kind == NodeKind::field && field->children.size() > 1) {
            if (field->text == u"named") table.object->fields[field->children[0]->text] = expression(*field->children[1]);
            else assign_index(table, expression(*field->children[0]), expression(*field->children[1]));
          }
        }
        return table;
      }
      case NodeKind::member:
        return node.children.size() > 1 ? index(expression(*node.children[0]), string_value(node.children[1]->text)) : nil_value();
      case NodeKind::index:
        return node.children.size() > 1 ? index(expression(*node.children[0]), expression(*node.children[1])) : nil_value();
      case NodeKind::unary: {
        const auto value = expression(*node.children[0]);
        if (node.text == u"not") return bool_value(!truth(value));
        if (node.text == u"-" && value.kind == RuntimeValue::Kind::number) return number_value(-value.number);
        if (node.text == u"+" && value.kind == RuntimeValue::Kind::number) return value;
        if (node.text == u"#") {
          if (value.kind == RuntimeValue::Kind::string) return number_value(value.string.size());
          if (value.kind == RuntimeValue::Kind::table && value.object) return number_value(value.object->array.size());
        }
        throw std::runtime_error("unsupported unary operation");
      }
      case NodeKind::binary: {
        const auto left = expression(*node.children[0]);
        if (node.text == u"and") return truth(left) ? expression(*node.children[1]) : left;
        if (node.text == u"or") return truth(left) ? left : expression(*node.children[1]);
        const auto right = expression(*node.children[1]);
        if (node.text == u"..") return string_value(stringify(left) + stringify(right));
        if (node.text == u"==" || node.text == u"~=") {
          bool equal = left.kind == right.kind;
          if (left.kind == RuntimeValue::Kind::number) equal = left.number == right.number;
          else if (left.kind == RuntimeValue::Kind::boolean) equal = left.boolean == right.boolean;
          else if (left.kind == RuntimeValue::Kind::string) equal = left.string == right.string;
          const bool is_equal = node.text == u"==" ? equal : !equal;
          return bool_value(is_equal);
        }
        if (left.kind == RuntimeValue::Kind::number && right.kind == RuntimeValue::Kind::number) {
          const auto a = left.number, b = right.number;
          if (node.text == u"+") return number_value(a + b);
          if (node.text == u"-") return number_value(a - b);
          if (node.text == u"*") return number_value(a * b);
          if (node.text == u"/" && b != 0) return number_value(a / b);
          if (node.text == u"//" && b != 0) return number_value(std::floor(a / b));
          if (node.text == u"%" && b != 0) return number_value(a - std::floor(a / b) * b);
          if (node.text == u"^") return number_value(std::pow(a, b));
          if (node.text == u"<") return bool_value(a < b);
          if (node.text == u">") return bool_value(a > b);
          if (node.text == u"<=") return bool_value(a <= b);
          if (node.text == u">=") return bool_value(a >= b);
        }
        if (left.kind == RuntimeValue::Kind::string && right.kind == RuntimeValue::Kind::string) {
          if (node.text == u"<") return bool_value(left.string < right.string);
          if (node.text == u">") return bool_value(left.string > right.string);
        }
        throw std::runtime_error("unsupported binary operation or operand types");
      }
      case NodeKind::if_expr:
        for (std::size_t i = 0; i + 1 < node.children.size(); i += 2)
          if (truth(expression(*node.children[i]))) return expression(*node.children[i + 1]);
        return node.children.size() % 2 ? expression(*node.children.back()) : nil_value();
      case NodeKind::call: case NodeKind::method_call: {
        auto values = expression_values(node);
        return values.empty() ? nil_value() : values.front();
      }
      default: throw std::runtime_error("unsupported expression node");
    }
  }
  std::vector<RuntimeValue> expression_list(const Node& node, std::size_t start) {
    std::vector<RuntimeValue> values;
    for (std::size_t i = start; i < node.children.size(); ++i) {
      auto value = expression(*node.children[i]);
      values.push_back(std::move(value));
    }
    return values;
  }
  static std::uint32_t bit32_number(const RuntimeValue& value) {
    if (value.kind != RuntimeValue::Kind::number || !std::isfinite(value.number)) return 0;
    double wrapped = std::fmod(std::trunc(value.number), 4294967296.0);
    if (wrapped < 0) wrapped += 4294967296.0;
    return static_cast<std::uint32_t>(wrapped);
  }
  static unsigned bit32_width(const std::vector<RuntimeValue>& args, std::size_t at, unsigned fallback) {
    if (args.size() <= at || args[at].kind != RuntimeValue::Kind::number) return fallback;
    const auto width = static_cast<long long>(args[at].number);
    if (width < 1 || width > 32) throw std::runtime_error("bit32 field width out of range");
    return static_cast<unsigned>(width);
  }
  std::vector<RuntimeValue> unpack(const std::vector<RuntimeValue>& args) {
    if (args.empty() || args[0].kind != RuntimeValue::Kind::table || !args[0].object) return {};
    const auto& array = args[0].object->array;
    long long first = args.size() > 1 && args[1].kind == RuntimeValue::Kind::number ? static_cast<long long>(args[1].number) : 1;
    long long last = args.size() > 2 && args[2].kind == RuntimeValue::Kind::number ? static_cast<long long>(args[2].number) : static_cast<long long>(array.size());
    first = std::max<long long>(1, first); last = std::min<long long>(static_cast<long long>(array.size()), last);
    if (last < first) return {};
    return std::vector<RuntimeValue>(array.begin() + first - 1, array.begin() + last);
  }
  std::vector<RuntimeValue> expression_values(const Node& node) {
    if (node.kind == NodeKind::vararg) return varargs_;
    if (node.kind == NodeKind::call && !node.children.empty()) return call(expression(*node.children[0]), node, 1, nil_value());
    if (node.kind == NodeKind::method_call && node.children.size() > 1) {
      const auto receiver = expression(*node.children[0]);
      return call(index(receiver, string_value(node.children[1]->text)), node, 2, receiver);
    }
    return {expression(node)};
  }
  std::vector<RuntimeValue> call(const RuntimeValue& callee, const Node& node, std::size_t arg_start, RuntimeValue receiver) {
    std::vector<RuntimeValue> args;
    if (node.kind == NodeKind::method_call) args.push_back(std::move(receiver));
    for (std::size_t i = arg_start; i < node.children.size(); ++i) {
      auto values = expression_values(*node.children[i]);
      if (i + 1 == node.children.size()) args.insert(args.end(), values.begin(), values.end());
      else if (!values.empty()) args.push_back(values.front());
    }
    if (callee.kind == RuntimeValue::Kind::function) return invoke(*callee.function, args);
    if (callee.kind == RuntimeValue::Kind::builtin) {
      const auto& name = callee.string;
      if (name == u"print" || name == u"warn") return {nil_value()};
      if (name == u"type") {
        if (args.empty()) return {string_value(u"nil")};
        static const std::u16string names[] = {u"unknown",u"nil",u"boolean",u"number",u"string",u"table",u"function",u"function"};
        return {string_value(names[static_cast<unsigned>(args[0].kind)])};
      }
      if (name == u"tostring") return {string_value(args.empty() ? u"nil" : stringify(args[0]))};
      if (name == u"tonumber") {
        if (!args.empty() && args[0].kind == RuntimeValue::Kind::number) return {args[0]};
        if (!args.empty() && args[0].kind == RuntimeValue::Kind::string) {
          std::string text; for (auto c : args[0].string) { if (c > 0x7f) return {nil_value()}; text.push_back(static_cast<char>(c)); }
          char* end = nullptr; const auto value = std::strtod(text.c_str(), &end);
          return {end && end != text.c_str() && !*end ? number_value(value) : nil_value()};
        }
        return {nil_value()};
      }
      if (name == u"assert") {
        if (args.empty() || !truth(args[0])) throw std::runtime_error(args.size() > 1 ? std::string(args[1].string.begin(), args[1].string.end()) : "assertion failed");
        return args;
      }
      if (name == u"error") {
        if (args.empty()) throw std::runtime_error("Lua error");
        const auto message = stringify(args[0]);
        throw std::runtime_error(std::string(message.begin(), message.end()));
      }
      if (name == u"setmetatable") {
        if (args.size() < 2 || args[0].kind != RuntimeValue::Kind::table || !args[0].object)
          throw std::runtime_error("setmetatable expects a table");
        if (args[1].kind == RuntimeValue::Kind::table && args[1].object) args[0].object->metatable = args[1].object;
        else if (args[1].kind == RuntimeValue::Kind::nil) args[0].object->metatable.reset();
        else throw std::runtime_error("metatable must be a table or nil");
        return {args[0]};
      }
      if (name == u"getmetatable") {
        if (args.empty() || args[0].kind != RuntimeValue::Kind::table || !args[0].object || !args[0].object->metatable) return {nil_value()};
        const auto protected_value = args[0].object->metatable->fields.find(u"__metatable");
        if (protected_value != args[0].object->metatable->fields.end()) return {protected_value->second};
        RuntimeValue meta; meta.kind = RuntimeValue::Kind::table; meta.object = args[0].object->metatable; return {meta};
      }
      if (name == u"rawget") {
        if (args.size() < 2) throw std::runtime_error("rawget expects a table and key");
        return {raw_index(args[0], args[1])};
      }
      if (name == u"rawset") {
        if (args.size() < 3) throw std::runtime_error("rawset expects a table, key, and value");
        raw_assign(args[0], args[1], args[2]); return {args[0]};
      }
      if (name == u"pcall") {
        if (args.empty()) return {bool_value(false), string_value(u"pcall expects a function")};
        if (args[0].kind != RuntimeValue::Kind::function) return {bool_value(false), string_value(u"attempt to call a non-function value")};
        std::vector<RuntimeValue> call_args(args.begin() + 1, args.end());
        try {
          auto values = invoke(*args[0].function, call_args);
          values.insert(values.begin(), bool_value(true));
          return values;
        } catch (const LimitError&) { throw; }
        catch (const std::exception& error) {
          const std::string message = error.what();
          return {bool_value(false), string_value(std::u16string(message.begin(), message.end()))};
        }
      }
      if (name.rfind(u"bit32.", 0) == 0) {
        std::uint32_t result = 0;
        if (name == u"bit32.band" || name == u"bit32.btest") {
          result = 0xffffffffu;
          for (const auto& arg : args) result &= bit32_number(arg);
          return name == u"bit32.btest" ? std::vector<RuntimeValue>{bool_value(result != 0)} : std::vector<RuntimeValue>{number_value(result)};
        }
        if (name == u"bit32.bor" || name == u"bit32.bxor") {
          for (const auto& arg : args) result = name == u"bit32.bor" ? result | bit32_number(arg) : result ^ bit32_number(arg);
          return {number_value(result)};
        }
        if (args.empty()) throw std::runtime_error("bit32 operation expects arguments");
        const auto value = bit32_number(args[0]);
        if (name == u"bit32.bnot") return {number_value(~value)};
        if (name == u"bit32.extract") {
          if (args.size() < 2 || args[1].kind != RuntimeValue::Kind::number) throw std::runtime_error("bit32 field position must be numeric");
          const auto field = static_cast<long long>(args[1].number);
          const auto width = bit32_width(args, 2, 1);
          if (field < 0 || field > 31 || field + width > 32) throw std::runtime_error("bit32 field out of range");
          const std::uint32_t mask = width == 32 ? 0xffffffffu : (std::uint32_t{1} << width) - 1;
          return {number_value((value >> field) & mask)};
        }
        if (name == u"bit32.replace") {
          if (args.size() < 3 || args[2].kind != RuntimeValue::Kind::number) throw std::runtime_error("bit32.replace expects value, replacement, and field");
          const auto field = static_cast<long long>(args[2].number);
          const auto width = bit32_width(args, 3, 1);
          if (field < 0 || field > 31 || field + width > 32) throw std::runtime_error("bit32 field out of range");
          const std::uint32_t mask = width == 32 ? 0xffffffffu : (std::uint32_t{1} << width) - 1;
          const auto replacement = bit32_number(args[1]);
          return {number_value((value & ~(mask << field)) | ((replacement & mask) << field))};
        }
        if (args.size() < 2 || args[1].kind != RuntimeValue::Kind::number) throw std::runtime_error("bit32 shift expects a numeric displacement");
        long long displacement = static_cast<long long>(args[1].number);
        bool rotate = name == u"bit32.lrotate" || name == u"bit32.rrotate";
        bool left = name == u"bit32.lshift" || name == u"bit32.lrotate";
        if (displacement < 0) { left = !left; displacement = -displacement; }
        if (rotate) {
          const unsigned shift = static_cast<unsigned>(displacement % 32);
          if (shift) result = left ? (value << shift) | (value >> (32 - shift)) : (value >> shift) | (value << (32 - shift));
          else result = value;
        } else if (name == u"bit32.arshift" && !left) {
          const auto shift = static_cast<unsigned>(std::min<long long>(displacement, 32));
          const bool negative = (value & 0x80000000u) != 0;
          if (shift == 0) result = value;
          else if (shift >= 32) result = negative ? 0xffffffffu : 0;
          else result = (value >> shift) | (negative ? (0xffffffffu << (32 - shift)) : 0);
        } else if (displacement >= 32) result = 0;
        else result = left ? value << displacement : value >> displacement;
        return {number_value(result)};
      }
      if (name == u"pairs" || name == u"ipairs") return {callee}; // Consumed directly by generic-for.
      if (name == u"select") {
        if (args.empty()) throw std::runtime_error("select expects an index");
        if (args[0].kind == RuntimeValue::Kind::string && args[0].string == u"#") return {number_value(args.size() - 1)};
        if (args[0].kind != RuntimeValue::Kind::number) throw std::runtime_error("select index must be a number or '#'");
        long long first = static_cast<long long>(args[0].number);
        const long long count = static_cast<long long>(args.size()) - 1;
        if (first < 0) first = count + first + 1;
        if (first < 1 || first > count + 1) throw std::runtime_error("select index out of range");
        return std::vector<RuntimeValue>(args.begin() + first, args.end());
      }
      if (name == u"unpack" || name == u"table.unpack") return unpack(args);
      if (name == u"table.insert") {
        if (args.size() < 2 || args[0].kind != RuntimeValue::Kind::table || !args[0].object) throw std::runtime_error("table.insert expects a table and value");
        auto& array = args[0].object->array;
        if (args.size() == 2) array.push_back(args[1]);
        else {
          const auto position = static_cast<std::size_t>(args[1].number);
          if (position < 1 || position > array.size() + 1) throw std::runtime_error("table.insert position out of range");
          array.insert(array.begin() + static_cast<std::ptrdiff_t>(position - 1), args[2]);
        }
        return {nil_value()};
      }
      if (name == u"table.remove") {
        if (args.empty() || args[0].kind != RuntimeValue::Kind::table || !args[0].object) throw std::runtime_error("table.remove expects a table");
        auto& array = args[0].object->array;
        if (array.empty()) return {nil_value()};
        const auto position = args.size() > 1 ? static_cast<std::size_t>(args[1].number) : array.size();
        if (position < 1 || position > array.size()) return {nil_value()};
        auto value = array[position - 1]; array.erase(array.begin() + static_cast<std::ptrdiff_t>(position - 1)); return {value};
      }
      if (name == u"table.clear") {
        if (args.empty() || args[0].kind != RuntimeValue::Kind::table || !args[0].object) throw std::runtime_error("table.clear expects a table");
        args[0].object->array.clear(); args[0].object->fields.clear(); return {args[0]};
      }
      if (name == u"table.create") {
        if (args.empty() || args[0].kind != RuntimeValue::Kind::number || args[0].number < 0 || args[0].number > 100000) throw std::runtime_error("table.create capacity out of range");
        auto result = table_value(); result.object->array.reserve(static_cast<std::size_t>(args[0].number));
        if (args.size() > 1 && args[1].kind != RuntimeValue::Kind::nil) result.object->array.resize(static_cast<std::size_t>(args[0].number), args[1]);
        return {result};
      }
      if (name == u"table.find") {
        if (args.size() < 2 || args[0].kind != RuntimeValue::Kind::table || !args[0].object) throw std::runtime_error("table.find expects a table and value");
        const std::size_t start = args.size() > 2 && args[2].kind == RuntimeValue::Kind::number && args[2].number > 1 ? static_cast<std::size_t>(args[2].number - 1) : 0;
        for (std::size_t i = start; i < args[0].object->array.size(); ++i) {
          const auto& a = args[0].object->array[i]; const auto& b = args[1];
          const bool equal = a.kind == b.kind && (a.kind == RuntimeValue::Kind::nil ||
            (a.kind == RuntimeValue::Kind::number && a.number == b.number) ||
            (a.kind == RuntimeValue::Kind::string && a.string == b.string) ||
            (a.kind == RuntimeValue::Kind::boolean && a.boolean == b.boolean) ||
            ((a.kind == RuntimeValue::Kind::table || a.kind == RuntimeValue::Kind::function) && a.object == b.object && a.function == b.function));
          if (equal) return {number_value(i + 1)};
        }
        return {nil_value()};
      }
      if (name == u"table.sort") {
        if (args.empty() || args[0].kind != RuntimeValue::Kind::table || !args[0].object) throw std::runtime_error("table.sort expects a table");
        auto& array = args[0].object->array;
        auto less = [&](const RuntimeValue& a, const RuntimeValue& b) {
          if (args.size() > 1 && args[1].kind == RuntimeValue::Kind::function) {
            auto compared = invoke(*args[1].function, {a, b});
            return !compared.empty() && truth(compared[0]);
          }
          if (a.kind == RuntimeValue::Kind::number && b.kind == RuntimeValue::Kind::number) return a.number < b.number;
          if (a.kind == RuntimeValue::Kind::string && b.kind == RuntimeValue::Kind::string) return a.string < b.string;
          throw std::runtime_error("table.sort values must have a consistent order or comparator");
        };
        std::stable_sort(array.begin(), array.end(), less); return {nil_value()};
      }
      if (name == u"table.concat") {
        if (args.empty() || args[0].kind != RuntimeValue::Kind::table || !args[0].object) throw std::runtime_error("table.concat expects a table");
        const auto separator = args.size() > 1 ? stringify(args[1]) : std::u16string{};
        std::u16string joined;
        for (std::size_t i = 0; i < args[0].object->array.size(); ++i) {
          if (i) joined += separator;
          joined += stringify(args[0].object->array[i]);
        }
        return {string_value(std::move(joined))};
      }
      if ((name == u"string.find" || name == u"string.match") && args.size() >= 2 && args[0].kind == RuntimeValue::Kind::string && args[1].kind == RuntimeValue::Kind::string) {
        const auto& text = args[0].string; const auto& pattern = args[1].string;
        const long long length = static_cast<long long>(text.size());
        long long init = args.size() > 2 && args[2].kind == RuntimeValue::Kind::number ? static_cast<long long>(args[2].number) : 1;
        if (init < 0) init = length + init + 1;
        init = std::clamp<long long>(init, 1, length + 1);
        const bool plain = args.size() > 3 && truth(args[3]);
        if (!plain && pattern.find_first_of(u"^$()%.[]*+-?") != std::u16string::npos)
          throw std::runtime_error("Lua patterns are not supported by native string.find/match yet; pass plain=true for literal search");
        const auto at = text.find(pattern, static_cast<std::size_t>(init - 1));
        if (at == std::u16string::npos) return name == u"string.find" ? std::vector<RuntimeValue>{nil_value()} : std::vector<RuntimeValue>{nil_value()};
        if (name == u"string.match") return {string_value(pattern.empty() ? std::u16string{} : text.substr(at, pattern.size()))};
        return {number_value(at + 1), number_value(at + pattern.size())};
      }
      if (name == u"string.len" && !args.empty() && args[0].kind == RuntimeValue::Kind::string) return {number_value(args[0].string.size())};
      if (name == u"string.sub" && args.size() >= 2 && args[0].kind == RuntimeValue::Kind::string && args[1].kind == RuntimeValue::Kind::number) {
        const auto length = static_cast<long long>(args[0].string.size());
        long long first = static_cast<long long>(args[1].number), last = args.size() > 2 ? static_cast<long long>(args[2].number) : length;
        if (first < 0) first += length + 1; if (last < 0) last += length + 1;
        first = std::max<long long>(1, first); last = std::min<long long>(length, last);
        if (last < first) return {string_value({})};
        return {string_value(args[0].string.substr(static_cast<std::size_t>(first - 1), static_cast<std::size_t>(last - first + 1)))};
      }
      if ((name == u"string.lower" || name == u"string.upper" || name == u"string.reverse") && !args.empty() && args[0].kind == RuntimeValue::Kind::string) {
        auto text = args[0].string;
        if (name == u"string.reverse") std::reverse(text.begin(), text.end());
        else for (auto& c : text) {
          if (name == u"string.lower" && c >= u'A' && c <= u'Z') c += u'a' - u'A';
          if (name == u"string.upper" && c >= u'a' && c <= u'z') c -= u'a' - u'A';
        }
        return {string_value(std::move(text))};
      }
      if (name == u"string.byte" && !args.empty() && args[0].kind == RuntimeValue::Kind::string) {
        const auto length = static_cast<long long>(args[0].string.size());
        long long first = args.size() > 1 && args[1].kind == RuntimeValue::Kind::number ? static_cast<long long>(args[1].number) : 1;
        long long last = args.size() > 2 && args[2].kind == RuntimeValue::Kind::number ? static_cast<long long>(args[2].number) : first;
        if (first < 0) first += length + 1; if (last < 0) last += length + 1;
        std::vector<RuntimeValue> bytes;
        for (auto i = std::max<long long>(1, first); i <= std::min<long long>(length, last); ++i)
          bytes.push_back(number_value(args[0].string[static_cast<std::size_t>(i - 1)]));
        return bytes;
      }
      if (name == u"string.char") {
        std::u16string text;
        for (const auto& arg : args) {
          if (arg.kind != RuntimeValue::Kind::number || arg.number < 0 || arg.number > 65535) throw std::runtime_error("string.char byte out of range");
          text.push_back(static_cast<char16_t>(static_cast<unsigned>(arg.number)));
        }
        return {string_value(std::move(text))};
      }
      if (name == u"string.rep" && args.size() >= 2 && args[0].kind == RuntimeValue::Kind::string && args[1].kind == RuntimeValue::Kind::number) {
        const auto count = std::clamp<long long>(static_cast<long long>(args[1].number), 0, 100000);
        std::u16string result; result.reserve(args[0].string.size() * static_cast<std::size_t>(count));
        for (long long i = 0; i < count; ++i) result += args[0].string;
        return {string_value(std::move(result))};
      }
      if (name.rfind(u"math.", 0) == 0 && !args.empty() && args[0].kind == RuntimeValue::Kind::number) {
        const auto n = args[0].number;
        if (name == u"math.abs") return {number_value(std::abs(n))};
        if (name == u"math.floor") return {number_value(std::floor(n))};
        if (name == u"math.ceil") return {number_value(std::ceil(n))};
        if (name == u"math.sqrt") return {number_value(std::sqrt(n))};
        if (name == u"math.sin") return {number_value(std::sin(n))};
        if (name == u"math.cos") return {number_value(std::cos(n))};
        if (name == u"math.tan") return {number_value(std::tan(n))};
        if (name == u"math.min" || name == u"math.max") {
          double value = n;
          for (std::size_t i = 1; i < args.size(); ++i) if (args[i].kind == RuntimeValue::Kind::number)
            value = name == u"math.min" ? std::min(value, args[i].number) : std::max(value, args[i].number);
          return {number_value(value)};
        }
      }
    }
    throw std::runtime_error("attempt to call a non-function or unsupported builtin");
  }
  std::vector<RuntimeValue> invoke(const RuntimeValue::Closure& closure, const std::vector<RuntimeValue>& args) {
    if (++call_depth_ > options_.call_depth_limit) { --call_depth_; throw LimitError("call depth limit exceeded"); }
    auto previous = std::move(cells_);
    auto previous_varargs = std::move(varargs_);
    cells_ = closure.captured;
    cells_.resize(previous.size());
    Node& fn = *closure.function_node;
    std::size_t fixed = fn.arity;
    bool has_vararg = false;
    for (std::size_t i = 0; i < fn.arity; ++i) {
      const auto& param = *fn.children[i];
      if (param.kind == NodeKind::vararg) { fixed = i; has_vararg = true; break; }
      if (param.kind == NodeKind::name && param.binding_id < cells_.size())
        cells_[param.binding_id] = std::make_shared<RuntimeValue>(i < args.size() ? args[i] : nil_value());
    }
    if (has_vararg && fixed < args.size()) varargs_.assign(args.begin() + fixed, args.end());
    std::vector<RuntimeValue> result;
    try {
      if (!fn.children.empty()) execute_block(*fn.children.back());
    } catch (const ReturnSignal& ret) { result = ret.values; }
    catch (...) { cells_ = std::move(previous); varargs_ = std::move(previous_varargs); --call_depth_; throw; }
    cells_ = std::move(previous);
    varargs_ = std::move(previous_varargs);
    --call_depth_;
    return result;
  }
  std::vector<RuntimeValue> values_for(const Node& node, std::size_t start) {
    std::vector<RuntimeValue> values;
    for (std::size_t i = start; i < node.children.size(); ++i) {
      auto rhs = expression_values(*node.children[i]);
      if (i + 1 == node.children.size()) values.insert(values.end(), rhs.begin(), rhs.end());
      else if (!rhs.empty()) values.push_back(rhs.front());
    }
    return values;
  }
  void assign_name(const Node& name, RuntimeValue value) {
    if (name.binding_id < cells_.size()) {
      if (!cells_[name.binding_id]) cells_[name.binding_id] = std::make_shared<RuntimeValue>();
      *cells_[name.binding_id] = std::move(value);
    } else globals_[name.text] = std::move(value);
  }
  void assign_target(const Node& target, RuntimeValue value) {
    if (target.kind == NodeKind::name) { assign_name(target, std::move(value)); return; }
    if (target.kind == NodeKind::member && target.children.size() == 2) {
      assign_index(expression(*target.children[0]), string_value(target.children[1]->text), std::move(value)); return;
    }
    if (target.kind == NodeKind::index && target.children.size() == 2) {
      assign_index(expression(*target.children[0]), expression(*target.children[1]), std::move(value)); return;
    }
    throw std::runtime_error("invalid assignment target");
  }
  void execute_block(const Node& block) {
    for (const auto& statement : block.children) execute_statement(*statement);
  }
  RuntimeValue compound_value(const Node& target, const RuntimeValue& rhs, std::u16string_view op) {
    const auto left = expression(target);
    if (op == u"+=" && left.kind == RuntimeValue::Kind::string && rhs.kind == RuntimeValue::Kind::string)
      return string_value(left.string + rhs.string);
    if (left.kind != RuntimeValue::Kind::number || rhs.kind != RuntimeValue::Kind::number)
      throw std::runtime_error("compound assignment requires supported operands");
    if (op == u"+=") return number_value(left.number + rhs.number);
    if (op == u"-=") return number_value(left.number - rhs.number);
    if (op == u"*=") return number_value(left.number * rhs.number);
    if (op == u"/=" && rhs.number != 0) return number_value(left.number / rhs.number);
    throw std::runtime_error("unsupported compound assignment");
  }
  void execute_statement(const Node& node) {
    tick();
    switch (node.kind) {
      case NodeKind::local_decl: {
        auto values = values_for(node, node.arity);
        for (std::size_t i = 0; i < node.arity; ++i) {
          const auto& name = *node.children[i];
          if (name.binding_id >= cells_.size()) continue;
          cells_[name.binding_id] = std::make_shared<RuntimeValue>(i < values.size() ? values[i] : nil_value());
        }
        return;
      }
      case NodeKind::local_function: {
        if (node.children.size() < 2) return;
        const auto& name = *node.children[0];
        if (name.binding_id < cells_.size()) cells_[name.binding_id] = std::make_shared<RuntimeValue>();
        auto value = expression(*node.children[1]);
        assign_name(name, std::move(value));
        return;
      }
      case NodeKind::assignment: {
        auto values = values_for(node, node.arity);
        for (std::size_t i = 0; i < node.arity; ++i) {
          auto value = i < values.size() ? values[i] : nil_value();
          if (node.text != u"=" && node.children[i]->kind == NodeKind::name)
            value = compound_value(*node.children[i], value, node.text);
          else if (node.text != u"=") throw std::runtime_error("compound assignment target is unsupported");
          assign_target(*node.children[i], std::move(value));
        }
        return;
      }
      case NodeKind::call_stmt: expression(*node.children[0]); return;
      case NodeKind::return_stmt: throw ReturnSignal{values_for(node, 0)};
      case NodeKind::break_stmt: throw BreakSignal{};
      case NodeKind::continue_stmt: throw ContinueSignal{};
      case NodeKind::do_stmt: execute_block(*node.children[0]); return;
      case NodeKind::if_stmt: {
        for (std::size_t i = 0; i < node.arity; ++i) {
          if (truth(expression(*node.children[2 * i]))) { execute_block(*node.children[2 * i + 1]); return; }
        }
        if (node.children.size() > node.arity * 2) execute_block(*node.children.back());
        return;
      }
      case NodeKind::while_stmt:
        while (truth(expression(*node.children[0]))) {
          try { execute_block(*node.children[1]); }
          catch (const ContinueSignal&) {}
          catch (const BreakSignal&) { break; }
        }
        return;
      case NodeKind::repeat_stmt:
        do {
          try { execute_block(*node.children[0]); }
          catch (const ContinueSignal&) {}
          catch (const BreakSignal&) { break; }
        } while (!truth(expression(*node.children[1])));
        return;
      case NodeKind::numeric_for: {
        const auto first = expression(*node.children[1]), last = expression(*node.children[2]);
        const auto step = node.children.size() > 4 ? expression(*node.children[3]) : number_value(1);
        if (first.kind != RuntimeValue::Kind::number || last.kind != RuntimeValue::Kind::number || step.kind != RuntimeValue::Kind::number || step.number == 0)
          throw std::runtime_error("numeric for bounds must be known numbers");
        const auto id = node.children[0]->binding_id;
        for (double value = first.number; step.number > 0 ? value <= last.number : value >= last.number; value += step.number) {
          tick(); if (id < cells_.size()) cells_[id] = std::make_shared<RuntimeValue>(number_value(value));
          try { execute_block(*node.children.back()); } catch (const ContinueSignal&) {} catch (const BreakSignal&) { break; }
        }
        return;
      }
      case NodeKind::generic_for: execute_generic_for(node); return;
      case NodeKind::block: execute_block(node); return;
      case NodeKind::function_decl: {
        if (node.children.empty()) return;
        RuntimeValue value; value.kind = RuntimeValue::Kind::function;
        value.function = std::make_shared<RuntimeValue::Closure>(); value.function->function_node = node.children.back().get(); value.function->captured = cells_;
        globals_[node.children[0]->text] = std::move(value); return;
      }
      default: throw std::runtime_error("unsupported statement node");
    }
  }
  void execute_generic_for(const Node& node) {
    if (node.arity == 0 || node.children.size() <= node.arity) return;
    const auto& iterator = *node.children[node.arity];
    if (iterator.kind != NodeKind::call || iterator.children.size() < 2 || iterator.children[0]->kind != NodeKind::name)
      throw std::runtime_error("unsupported generic-for iterator");
    const auto& iterator_name = iterator.children[0]->text;
    if (iterator_name != u"ipairs" && iterator_name != u"pairs") throw std::runtime_error("unsupported generic-for iterator");
    const auto table = expression(*iterator.children[1]);
    if (table.kind != RuntimeValue::Kind::table || !table.object) return;
    const auto first_id = node.children[0]->binding_id;
    const auto second_id = node.arity > 1 ? node.children[1]->binding_id : std::numeric_limits<std::size_t>::max();
    if (iterator_name == u"ipairs") {
      for (std::size_t i = 0; i < table.object->array.size(); ++i) {
        tick();
        if (first_id < cells_.size()) cells_[first_id] = std::make_shared<RuntimeValue>(number_value(i + 1));
        if (second_id < cells_.size()) cells_[second_id] = std::make_shared<RuntimeValue>(table.object->array[i]);
        try { execute_block(*node.children.back()); } catch (const ContinueSignal&) {} catch (const BreakSignal&) { break; }
      }
    } else {
      for (const auto& [key, value] : table.object->fields) {
        tick();
        if (first_id < cells_.size()) cells_[first_id] = std::make_shared<RuntimeValue>(string_value(key));
        if (second_id < cells_.size()) cells_[second_id] = std::make_shared<RuntimeValue>(value);
        try { execute_block(*node.children.back()); } catch (const ContinueSignal&) {} catch (const BreakSignal&) { break; }
      }
    }
  }
};
}  // namespace

ExecutionResult execute(Node& root, RuntimeOptions options) { return Interpreter(root, std::move(options)).run(); }
}  // namespace prometheus
