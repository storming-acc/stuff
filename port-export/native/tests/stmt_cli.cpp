// Driver for the statement entry points of the evaluator (native/core/evaluator.hpp, exec_root).
// Reads Lua chunks separated by "#####" lines. --steps N sets the step limit (default 2e7). Each chunk runs in a fresh Machine: its top-level
// statements run one at a time in the root scope, as flow.js `rt.Bn` does for the 03-str decoder.
// After each statement it prints:
//   stmt <index> none|break|continue|return [values]   or   error <LuaError|LuaLimitError>: <message>
//   var v1 <value>  var v2 ...  var v3 ...               (root-scope values, nil when undeclared)
//   swallows <count>
// then "#####". A chunk that does not parse prints "invalid" in place of its report.
#include <cmath>
#include <cstdio>
#include <iostream>
#include <sstream>
#include <string>

#include "../core/evaluator.hpp"
#include "../core/parser.hpp"
#include "../core/passes.hpp"

namespace {

using prometheus::evaluator::LuaError;
using prometheus::evaluator::LuaLimitError;
using prometheus::evaluator::Machine;
using prometheus::evaluator::Options;
using prometheus::runtime::Value;

// The same rendering as eval_cli: nil, booleans, integers below 1e15, "big" for other numbers,
// quoted strings, "table" and "function".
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

long step_limit = 20000000;  // --steps N (0 disables the limit)

void report(const std::string& source, std::ostream& out) {
  prometheus::ParseResult parsed;
  prometheus::js::NP chunk;
  try {
    parsed = prometheus::parse(std::u16string(source.begin(), source.end()));
    chunk = prometheus::lower_chunk(*parsed.root);
  } catch (...) {
    out << "invalid\n";
    return;
  }
  prometheus::evaluator::Options options;
  options.step_limit = step_limit;
  Machine machine(options);
  std::size_t index = 0;
  for (const auto& statement : chunk->list) {
    try {
      Machine::Outcome outcome = machine.exec_root(*statement);
      out << "stmt " << index << " " << outcome.flow;
      for (const Value& value : outcome.values) out << " " << show(value);
      out << "\n";
    } catch (const LuaLimitError& error) {
      out << "error LuaLimitError: " << error.what() << "\n";
    } catch (const LuaError& error) {
      out << "error LuaError: " << error.what() << "\n";
    }
    for (const char* name : {"v1", "v2", "v3"}) {
      out << "var " << name << " " << show(machine.root_value(name)) << "\n";
    }
    out << "swallows " << machine.swallows() << "\n";
    index += 1;
  }
  out << "#####\n";
}

}  // namespace

int main(int argc, char** argv) {
  for (int i = 1; i + 1 < argc; ++i) {
    if (std::string(argv[i]) == "--steps") step_limit = std::stol(argv[i + 1]);
  }
  std::stringstream all;
  all << std::cin.rdbuf();
  std::istringstream lines(all.str());
  std::string line;
  std::string chunk;
  while (std::getline(lines, line)) {
    if (line == "#####") {
      report(chunk, std::cout);
      chunk.clear();
    } else {
      chunk += line + "\n";
    }
  }
  if (chunk.find_first_not_of(" \n\t") != std::string::npos) report(chunk, std::cout);
  return 0;
}
