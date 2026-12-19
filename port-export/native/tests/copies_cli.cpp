// Driver for native/core/copy_chains.{hpp,cpp}. Reads Lua chunks separated by "#####" lines and,
// for each chunk, resolves it and prints:
//   single <n>               the number of single-assignment entries, in map order
//   entry <binding> <desc>   binding = creation-order id; desc = expression kind and details
//   copies <m>
//   alias <from> <to>        copy chains (JS Pn), in map order
//   #####
// A chunk that does not parse prints "invalid" in place of its report.
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "../core/copy_chains.hpp"
#include "../core/parser.hpp"
#include "../core/passes.hpp"
#include "../core/scope.hpp"

namespace {

using prometheus::js::JK;
using prometheus::js::JN;

std::string describe(const JN* node) {
  if (!node) return "null";
  switch (node->kind) {
    case JK::Name:
      return "Name " + (node->binding ? std::to_string(node->binding->id) : std::string("-"));
    case JK::Number:
      return "Number " + std::to_string(static_cast<long long>(node->num));
    case JK::String: {
      std::string text;
      for (const char16_t unit : node->str) text += static_cast<char>(unit < 0x80 ? unit : '?');
      return "String " + text;
    }
    case JK::Function: return "Function";
    case JK::Table: return "Table";
    case JK::Call: return "Call";
    case JK::MethodCall: return "MethodCall";
    case JK::Index: return "Index";
    case JK::Binary: return "Binary";
    case JK::Unary: return "Unary";
    case JK::Paren: return "Paren";
    case JK::Nil: return "Nil";
    case JK::True: return "True";
    case JK::False: return "False";
    case JK::Vararg: return "Vararg";
    default: return "Other";
  }
}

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
  prometheus::js::Resolution resolution = prometheus::js::resolve(*chunk);
  auto map = prometheus::copychains::single_assignments(*chunk);
  out << "single " << map.value.size() << "\n";
  for (const auto* binding : map.order) {
    if (!map.value.count(binding)) continue;
    out << "entry " << binding->id << " " << describe(map.value.at(binding)) << "\n";
  }
  auto aliases = prometheus::copychains::copy_targets(map);
  out << "copies " << aliases.size() << "\n";
  for (const auto& [from, to] : aliases) out << "alias " << from->id << " " << to->id << "\n";
  out << "#####\n";
}

}  // namespace

int main() {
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
