// Driver for the 06-proxy binding layer (native/core/proxy.cpp). Reads Lua chunks separated by a
// line "#####" and prints, for each chunk, one report in the same format as scripts/diff-proxy.js:
//   defs <count>
//   def <index> <name> <value kind>          (the definitions, in walk order)
//   aliases <indices, comma-separated> | aliases -
//   proxy <index> none | proxy <index> <field> <set key> <get key>
//   #####
// A chunk that does not parse prints "invalid" in place of its report.
#include <iostream>
#include <map>
#include <sstream>
#include <string>

#include "../core/parser.hpp"
#include "../core/passes.hpp"
#include "../core/proxy.hpp"
#include "../core/scope.hpp"

namespace {

const char* const kKindNames[] = {
    "Block", "Nil", "True", "False", "Vararg", "Number", "String", "Name", "Function", "Table", "Entry",
    "Binary", "Unary", "Index", "Call", "MethodCall", "Paren", "LocalDeclaration", "LocalFunction",
    "FunctionDeclaration", "Assignment", "CallStatement", "Return", "Break", "Continue", "Do", "While",
    "Repeat", "If", "NumericFor", "GenericFor",
};

// Names in the gate are ASCII; anything else is printed as '?' on both sides.
std::string ascii(const std::u16string& text) {
  std::string out;
  for (const char16_t unit : text) out += static_cast<char>(unit < 0x80 ? unit : '?');
  return out;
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
  // The resolution owns the bindings that the definitions point at; keep it alive for the report.
  const prometheus::js::Resolution resolution = prometheus::js::resolve(*chunk);
  const prometheus::proxy::Definitions defs = prometheus::proxy::definitions(*chunk);
  out << "defs " << defs.order.size() << "\n";
  for (std::size_t i = 0; i < defs.order.size(); ++i) {
    const prometheus::js::JN* value = defs.value.at(defs.order[i]);
    out << "def " << i << " " << ascii(defs.order[i]->name) << " "
        << kKindNames[static_cast<int>(value->kind)] << "\n";
  }
  const auto aliases = prometheus::proxy::setmetatable_aliases(defs);
  std::string listed;
  for (std::size_t i = 0; i < defs.order.size(); ++i) {
    if (!aliases.count(defs.order[i])) continue;
    listed += (listed.empty() ? "" : ",") + std::to_string(i);
  }
  out << "aliases " << (listed.empty() ? std::string("-") : listed) << "\n";
  for (std::size_t i = 0; i < defs.order.size(); ++i) {
    const auto found = prometheus::proxy::proxy_call(*defs.value.at(defs.order[i]), aliases, defs);
    if (!found) {
      out << "proxy " << i << " none\n";
    } else {
      out << "proxy " << i << " " << found->field << " " << found->set_key << " " << found->get_key << "\n";
    }
  }
  (void)resolution;
}

}  // namespace

int main() {
  std::stringstream all;
  all << std::cin.rdbuf();
  std::string block;
  std::string line;
  std::istringstream lines(all.str());
  while (std::getline(lines, line)) {
    if (line == "#####") {
      report(block, std::cout);
      std::cout << "#####\n";
      block.clear();
    } else {
      block += line + "\n";
    }
  }
  return 0;
}
