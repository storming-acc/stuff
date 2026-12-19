// Driver for the evaluator port (native/core/evaluator.hpp). Reads a Lua source on stdin and
// prints, for the reference comparison in scripts/diff-interp.js:
//   result <value> ...   or   error <LuaError|LuaLimitError|internal>: <message>
//   steps <n>
// Usage: eval_cli [--steps N] [--depth N] [--lenient]
// Values: nil, true/false, integers below 1e15 (0 for -0), "big" for other numbers, "text" for
// strings, table, function.

#include <cmath>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

#include "../core/evaluator.hpp"
#include "../core/parser.hpp"
#include "../core/passes.hpp"

using prometheus::evaluator::LuaError;
using prometheus::evaluator::LuaLimitError;
using prometheus::evaluator::Machine;
using prometheus::evaluator::Options;
using prometheus::runtime::Value;

namespace {

std::string show(const Value& value) {
  if (std::holds_alternative<std::monostate>(value)) return "nil";
  if (const bool* b = std::get_if<bool>(&value)) return *b ? "true" : "false";
  if (const double* d = std::get_if<double>(&value)) {
    if (*d == std::floor(*d) && std::fabs(*d) < 1e15) {
      if (*d == 0) return "0";
      char buffer[64];
      std::snprintf(buffer, sizeof buffer, "%.0f", *d);
      return buffer;
    }
    return "big";
  }
  if (const std::string* s = std::get_if<std::string>(&value)) return "\"" + *s + "\"";
  if (std::holds_alternative<prometheus::runtime::Table*>(value)) return "table";
  return "function";
}

}  // namespace

int main(int argc, char** argv) {
  Options options;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--steps" && i + 1 < argc) options.step_limit = std::stol(argv[++i]);
    else if (arg == "--depth" && i + 1 < argc) options.call_depth = std::stoi(argv[++i]);
    else if (arg == "--lenient") options.lenient = true;
  }
  const std::string bytes((std::istreambuf_iterator<char>(std::cin)), std::istreambuf_iterator<char>());
  const std::u16string source(bytes.begin(), bytes.end());

  prometheus::ParseResult parsed;
  prometheus::js::NP chunk;
  try {
    parsed = prometheus::parse(source);
    chunk = prometheus::lower_chunk(*parsed.root);
  } catch (const prometheus::ParseError&) {
    std::cout << "parse-error\n";
    return 0;
  } catch (const std::exception& error) {
    std::cout << "unsupported " << error.what() << "\n";
    return 0;
  }

  Machine machine(options);
  try {
    const auto values = machine.run(*chunk, {});
    std::cout << "result";
    for (const Value& value : values) std::cout << " " << show(value);
    std::cout << "\n";
  } catch (const LuaError& error) {
    std::cout << "error LuaError: " << error.what() << "\n";
  } catch (const LuaLimitError& error) {
    std::cout << "error LuaLimitError: " << error.what() << "\n";
  } catch (const std::exception& error) {
    std::cout << "error internal: " << error.what() << "\n";
  }
  std::cout << "steps " << machine.steps() << "\n";
  return 0;
}
