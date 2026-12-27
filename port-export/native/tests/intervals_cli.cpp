// Driver for native/core/intervals.{hpp,cpp}. Reads cases separated by "#####" lines from stdin.
// Case format (tokens separated by spaces):
//   pos K | pos -          the counter binding K (0-3), or none
//   block ...              a block: "{" statements "}"
//   ids a b c ...          the block ids given to assign_intervals
// Statements: "if" COND "{" BLOCK "}" ("elseif" COND "{" BLOCK "}")* ["else" "{" BLOCK "}"] "end",
// or "x" for an opaque statement. Expressions: "B" OP E E (binary), "N" VALUE, "V" K|"-" (name),
// "P" E (paren), "C" (call). Each block gets an ordinal (its JN num) in the order it is read.
// Output per case: "intervals <n>", "iv <index> <lo> <hi> <ord>", "assign", "id <id> <index>",
// "dead <indices>", "conflict <id> <reason>", then "#####".

#include <cstdio>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <sstream>
#include <string>
#include <vector>

#include "../core/intervals.hpp"

using namespace prometheus;
using js::Binding;
using js::JK;
using js::JN;
using js::NP;

namespace {

struct Reader {
  std::vector<std::string> tokens;
  size_t at = 0;
  int next_ordinal = 0;
  std::vector<Binding>* bindings = nullptr;

  const std::string& take() { return tokens.at(at++); }
  void expect(const std::string& want) {
    if (take() != want) throw std::runtime_error("expected " + want);
  }

  NP block() {
    expect("{");
    NP out(new JN(JK::Block));
    out->num = next_ordinal++;
    while (tokens.at(at) != "}") out->list.push_back(statement());
    expect("}");
    return out;
  }

  NP statement() {
    if (tokens.at(at) == "x") {
      take();
      return NP(new JN(JK::Break));
    }
    expect("if");
    NP node(new JN(JK::If));
    node->a = expression();
    node->b = block();
    while (tokens.at(at) == "elseif") {
      take();
      auto condition = expression();
      auto body = block();
      node->elifs.emplace_back(std::move(condition), std::move(body));
    }
    if (tokens.at(at) == "else") {
      take();
      node->els = block();
    }
    expect("end");
    return node;
  }

  NP expression() {
    std::string tag = take();
    if (tag == "B") {
      NP node(new JN(JK::Binary));
      std::string op = take();
      node->str = js::S(op.begin(), op.end());
      node->a = expression();
      node->b = expression();
      return node;
    }
    if (tag == "N") {
      NP node(new JN(JK::Number));
      node->num = std::stod(take());
      return node;
    }
    if (tag == "V") {
      NP node(new JN(JK::Name));
      std::string k = take();
      node->binding = k == "-" ? nullptr : &(*bindings)[std::stoi(k)];
      return node;
    }
    if (tag == "P") {
      NP node(new JN(JK::Paren));
      node->a = expression();
      return node;
    }
    if (tag == "C") return NP(new JN(JK::Call));
    throw std::runtime_error("bad expression " + tag);
  }
};

std::string fmt(double value) {
  if (value == std::numeric_limits<double>::infinity()) return "Infinity";
  if (value == -std::numeric_limits<double>::infinity()) return "-Infinity";
  char buffer[32];
  std::snprintf(buffer, sizeof buffer, "%lld", static_cast<long long>(value));
  return buffer;
}

}  // namespace

int main() {
  std::stringstream all;
  all << std::cin.rdbuf();
  std::string text = all.str();
  std::vector<std::string> cases;
  std::string current;
  std::istringstream lines(text);
  std::string line;
  while (std::getline(lines, line)) {
    if (line == "#####") {
      cases.push_back(current);
      current.clear();
    } else {
      current += line + "\n";
    }
  }
  if (!current.empty()) cases.push_back(current);

  for (const std::string& source : cases) {
    if (source.find_first_not_of(" \n\t") == std::string::npos) continue;
    std::vector<Binding> bindings(4);
    for (int k = 0; k < 4; ++k) bindings[k].id = k;
    Reader reader;
    reader.bindings = &bindings;
    const Binding* pos = nullptr;
    std::vector<double> ids;
    NP body;
    std::istringstream rows(source);
    std::string row;
    while (std::getline(rows, row)) {
      std::istringstream words(row);
      std::vector<std::string> parts;
      std::string word;
      while (words >> word) parts.push_back(word);
      if (parts.empty()) continue;
      if (parts[0] == "pos") {
        pos = parts[1] == "-" ? nullptr : &bindings[std::stoi(parts[1])];
      } else if (parts[0] == "block") {
        reader.tokens.assign(parts.begin() + 1, parts.end());
        reader.at = 0;
        body = reader.block();
      } else if (parts[0] == "ids") {
        for (size_t i = 1; i < parts.size(); ++i) ids.push_back(std::stod(parts[i]));
      }
    }
    if (!body) throw std::runtime_error("case without a block");
    auto intervals = intervals::collect_intervals(*body, pos);
    std::printf("intervals %zu\n", intervals.size());
    for (const auto& iv : intervals) {
      std::printf("iv %zu %s %s %d\n", iv.index, fmt(iv.lo).c_str(), fmt(iv.hi).c_str(), static_cast<int>(iv.body->num));
    }
    auto result = intervals::assign_intervals(intervals, ids);
    std::printf("assign\n");
    for (const auto& [id, index] : result.by_id) {
      std::printf("id %s %zu\n", fmt(id).c_str(), index);
    }
    std::printf("dead");
    for (size_t index : result.dead) std::printf(" %zu", index);
    std::printf("\n");
    for (const auto& conflict : result.conflicts) {
      std::printf("conflict %s %s\n", fmt(conflict.id).c_str(), conflict.reason.c_str());
    }
    std::printf("#####\n");
  }
  return 0;
}
