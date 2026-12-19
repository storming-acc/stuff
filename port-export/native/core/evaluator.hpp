#pragma once

// Port of src/flow.js module `v` (the Interpreter) over the runtime values of runtime.hpp, and the
// stdlib subset it needs (`setmetatable`, installed as a native function). The tree is the
// JavaScript-shaped syntax of js_ast.hpp (lower_chunk), so the same source gives the same nodes as
// the reference. Scope lookups are by name, as in the reference.
//
// Not ported: the rest of the standard library, goto, string metatables, string indexing, and
// number formatting outside integers below 1e15 (other numbers print as "big" in the driver; the
// concatenation of such numbers raises a LuaError here rather than producing text).

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "js_ast.hpp"
#include "runtime.hpp"

namespace prometheus {
namespace evaluator {

// flow.js Interpreter options: x (step limit, 0 disables), ge (call depth), lenient.
struct Options {
  long step_limit = 20000000;
  int call_depth = 200;
  bool lenient = false;
};

// flow.js LuaError and LuaLimitError.
class LuaError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};
class LuaLimitError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

// flow.js sandbox error (`b.sandbox`): thrown by the _ENV sandbox; pcall and xpcall rethrow it.
class SandboxError : public LuaError {
 public:
  using LuaError::LuaError;
};


// One interpreter run. The objects created by a run (tables, functions) live as long as the
// Machine, so values returned by run() stay valid until the Machine is destroyed.
class Machine {
 public:
  explicit Machine(Options options = {});
  ~Machine();
  Machine(const Machine&) = delete;
  Machine& operator=(const Machine&) = delete;

  // flow.js wi(): runs a chunk (the Block from lower_chunk) with the arguments as varargs.
  std::vector<runtime::Value> run(const js::JN& chunk, const std::vector<runtime::Value>& args);
  // flow.js steps (every tick, including native calls).
  long steps() const;

  // Probe entry points for the 06-proxy port (flow.js aa and af): a closure for a Function node in
  // a scope with no parent (`new Scope(null)`), a call of any callable value, and a new table.
  runtime::Value closure(const js::JN& function);
  std::vector<runtime::Value> call(const runtime::Value& fn, const std::vector<runtime::Value>& args);
  runtime::Table* new_table();

  // Statement entry points for the 03-str decoder (flow.js `rt.Bn` run on the root scope `rt.Te()`).
  // `flow` is "none", "break", "continue" or "return" (the flow.js signal, with values for return).
  struct Outcome {
    std::string flow;
    std::vector<runtime::Value> values;
  };
  Outcome exec_root(const js::JN& statement);
  // The value of a name declared in the root scope (flow.js `rt.Te().lookup(name).value`), or nil.
  runtime::Value root_value(const std::string& name);
  // flow.js `rt.swallows`: the number of errors caught by pcall or xpcall so far.
  long swallows() const;

  // ----- services for the 03-str decoder (flow.js `rt` and the ops module `p`) -----------------
  runtime::Table* globals_table();
  long step_limit() const;
  void set_steps(long value);
  // flow.js scope.lookup(name) on the root scope: the cell, or null.
  runtime::Cell* root_cell(const std::string& name);
  // flow.js rt.eval(node, root scope): a closure for a Function node.
  runtime::Value function_value(const js::JN& function);
  // The Function node of a Lua closure (flow.js LuaFunction.node), or null.
  const js::JN* function_node(const runtime::Value& value);
  // flow.js callable check: a Lua closure or a native function.
  bool is_callable(const runtime::Value& value);
  runtime::Value index_value(const runtime::Value& base, const runtime::Value& key);
  runtime::Value arith_value(const std::string& op, const runtime::Value& a, const runtime::Value& b);
  runtime::Value concat_value(const runtime::Value& b, const runtime::Value& c);
  bool equals_value(const runtime::Value& b, const runtime::Value& c);
  bool less_value(const runtime::Value& b, const runtime::Value& c);
  bool less_equal_value(const runtime::Value& b, const runtime::Value& c);
  runtime::Value negate_value(const runtime::Value& value);
  runtime::Value length_value(const runtime::Value& value);
  // flow.js ad(rt): installs the _ENV sandbox table in the globals.
  void install_sandbox();

  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
};

// flow.js he(): "nil", "boolean", "number", "string", "table", "function" or "userdata".
std::string type_name(const runtime::Value& value);

}  // namespace evaluator
}  // namespace prometheus
