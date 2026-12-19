#pragma once

#include "parser.hpp"

#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace prometheus {

struct RuntimeValue {
  enum class Kind { unknown, nil, boolean, number, string, table, function, builtin } kind = Kind::unknown;
  bool boolean = false;
  double number = 0;
  std::u16string string;
  struct Object;
  struct Closure;
  std::shared_ptr<Object> object;
  std::shared_ptr<Closure> function;
};

struct RuntimeValue::Object {
  std::vector<RuntimeValue> array;
  std::unordered_map<std::u16string, RuntimeValue> fields;
  std::shared_ptr<Object> metatable;
};
struct RuntimeValue::Closure {
  Node* function_node = nullptr;
  std::vector<std::shared_ptr<RuntimeValue>> captured;
};

struct RuntimeOptions {
  std::size_t step_limit = 100000;
  std::size_t call_depth_limit = 128;
  std::unordered_map<std::u16string, RuntimeValue> globals;
};

struct ExecutionResult {
  std::vector<RuntimeValue> returns;
  std::unordered_map<std::u16string, RuntimeValue> globals;
  std::size_t steps = 0;
};

// Executes the supported Lua subset with an instruction budget. Unsupported
// operations fail explicitly instead of silently producing guessed results.
ExecutionResult execute(Node& root, RuntimeOptions options = {});

}  // namespace prometheus
