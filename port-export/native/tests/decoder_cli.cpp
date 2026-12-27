// Driver for the 03-str decoder evaluator (native/core/decoder.cpp). Reads Lua chunks separated by a
// line "#####". For each chunk, prints one report (the JavaScript reference prints the same format,
// see scripts/diff-decoder.js):
//   ok | invalid
//   skip <statement index>...      (or "skip -")
//   failures <n>
//   caches <n>
//   unfoldable <n>
//   tainted <n>
//   decl <index> <name> <unfoldable 0|1> <tainted 0|1> <value>
//   fold <value>      (one per Name, Index, Binary, Unary, Call, MethodCall node, in pre-order)
//   #####
// A value is: "nil", "b0"/"b1", "n<hex IEEE bits>", "s<hex UTF-8 bytes>", "t" (table), "f" (function),
// or "-" when there is none.
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "../core/copy_chains.hpp"
#include "../core/passes.hpp"
#include "../core/decoder.hpp"
#include "../core/js_ast.hpp"
#include "../core/parser.hpp"
#include "../core/scope.hpp"

namespace {

using prometheus::js::JK;
using prometheus::js::JN;

std::string ascii(const std::u16string& text) {
  std::string out;
  for (const char16_t unit : text) out += static_cast<char>(unit < 0x80 ? unit : '?');
  return out;
}

std::string hex(const std::string& bytes) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (const unsigned char c : bytes) {
    out += digits[c >> 4];
    out += digits[c & 15];
  }
  return out;
}

std::string encode(const prometheus::runtime::Value& value) {
  using prometheus::runtime::Function;
  using prometheus::runtime::Table;
  if (std::holds_alternative<std::monostate>(value)) return "nil";
  if (const bool* b = std::get_if<bool>(&value)) return *b ? "b1" : "b0";
  if (const double* d = std::get_if<double>(&value)) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, d, sizeof bits);
    std::ostringstream out;
    out << "n" << std::hex << bits;
    return out.str();
  }
  if (const std::string* s = std::get_if<std::string>(&value)) return "s" + hex(*s);
  if (std::holds_alternative<Table*>(value)) return "t";
  if (std::holds_alternative<Function*>(value)) return "f";
  return "-";
}

// The literal a fold result denotes (nil, boolean, number or string node).
std::string encode_literal(const JN& node) {
  switch (node.kind) {
    case JK::Nil:
      return "nil";
    case JK::True:
      return "b1";
    case JK::False:
      return "b0";
    case JK::Number: {
      std::uint64_t bits = 0;
      std::memcpy(&bits, &node.num, sizeof bits);
      std::ostringstream out;
      out << "n" << std::hex << bits;
      return out.str();
    }
    case JK::String:
      return "s" + hex(ascii(node.str));
    default:
      return "?";
  }
}

bool is_fold_kind(JK kind) {
  return kind == JK::Name || kind == JK::Index || kind == JK::Binary || kind == JK::Unary ||
         kind == JK::Call || kind == JK::MethodCall;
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
  out << "ok\n";
  prometheus::js::Resolution resolution = prometheus::js::resolve(*chunk);
  prometheus::decoder::Evaluator evaluator(*chunk);
  evaluator.prepare();

  // Statement indexes of the skipped statements.
  std::vector<std::size_t> skipped;
  for (const JN* statement : evaluator.skipped()) {
    for (std::size_t i = 0; i < chunk->list.size(); ++i) {
      if (chunk->list[i].get() == statement) skipped.push_back(i);
    }
  }
  out << "skip";
  if (skipped.empty()) out << " -";
  for (const std::size_t index : skipped) out << " " << index;
  out << "\n";
  out << "failures " << evaluator.failure_count() << "\n";
  out << "caches " << evaluator.cache_count() << "\n";
  out << "unfoldable " << evaluator.unfoldable().size() << "\n";
  out << "tainted " << evaluator.tainted().size() << "\n";
  std::size_t index = 0;
  for (const auto& declaration : evaluator.declarations()) {
    const auto value = evaluator.values().find(declaration.binding);
    out << "decl " << index << " " << ascii(declaration.name) << " "
        << (evaluator.unfoldable().count(declaration.binding) ? 1 : 0) << " "
        << (evaluator.tainted().count(declaration.binding) ? 1 : 0) << " "
        << (value == evaluator.values().end() ? std::string("-") : encode(value->second)) << "\n";
    index += 1;
  }

  // Pre-order fold results. The JavaScript walk visits the same nodes in the same order.
  std::vector<const JN*> order;
  std::function<void(const JN&)> visit = [&](const JN& node) {
    order.push_back(&node);
    prometheus::js::for_each_child(const_cast<JN&>(node), [&](prometheus::js::NP& child) {
      if (child) visit(*child);
    });
  };
  visit(*chunk);
  for (const JN* node : order) {
    if (is_fold_kind(node->kind)) {
      const auto folded = evaluator.fold(*node);
      out << "fold " << (folded ? encode_literal(*folded) : std::string("-")) << "\n";
    }
  }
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
