// Driver for the runtime port (src/flow.js modules `o` and `n`). Reads one operation per line on
// stdin and prints the observable state. Blocks run through runtime::attempt, witness, and record,
// as in the reference. Used by scripts/diff-runtime.js.
//
// Operations (tokens separated by spaces; values: nil, true, false, n<number>, s<word>, T<id>, F<id>):
//   table T<id>            create a table
//   fn F<id>               create a function value
//   cell C<id> <value>     create a cell holding a value
//   set T<id> <key> <val>  table set (nil deletes)
//   meta T<id> <T<id>|nil> setmetatable
//   cellset C<id> <value>  cell write (touch, then assign)
//   begin attempt|witness|record ... end ok|throw|commit|undo
//   (throw, commit and undo apply to attempt blocks; throw raises at the end of the block)
// After each top-level statement the state of every table and cell is printed in creation order;
// each block report is printed when the block ends.

#include "../core/runtime.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace prometheus::runtime;

namespace {

struct Names {
  std::map<const void*, std::string> name;
  std::vector<Table*> tables;
  std::vector<Cell*> cells;
  std::vector<std::unique_ptr<Table>> table_store;
  std::vector<std::unique_ptr<Cell>> cell_store;
  std::vector<std::unique_ptr<Function>> function_store;
  std::map<std::string, Table*> table_by_name;
  std::map<std::string, Cell*> cell_by_name;
  std::map<std::string, Function*> function_by_name;
};

Names g;

std::string number_text(double x) {
  char buffer[64];
  if (x == std::floor(x) && std::fabs(x) < 1e15) {
    std::snprintf(buffer, sizeof buffer, "%.0f", x);
  } else {
    std::snprintf(buffer, sizeof buffer, "%.3f", x);
  }
  return buffer;
}

std::string value_text(const Value& v) {
  if (std::holds_alternative<std::monostate>(v)) return "nil";
  if (const bool* b = std::get_if<bool>(&v)) return *b ? "true" : "false";
  if (const double* d = std::get_if<double>(&v)) return "n" + number_text(*d);
  if (const std::string* s = std::get_if<std::string>(&v)) return "s" + *s;
  if (Table* const* t = std::get_if<Table*>(&v)) return g.name.at(*t);
  return g.name.at(std::get<Function*>(v));
}

Value parse_value(const std::string& token) {
  if (token == "nil") return Value();
  if (token == "true") return Value(true);
  if (token == "false") return Value(false);
  if (token[0] == 'n') return Value(std::stod(token.substr(1)));
  if (token[0] == 's') return Value(token.substr(1));
  if (token[0] == 'T') return Value(g.table_by_name.at(token));
  if (token[0] == 'F') return Value(g.function_by_name.at(token));
  throw std::runtime_error("bad value " + token);
}

std::string state_text() {
  std::string out;
  for (Table* table : g.tables) {
    out += g.name.at(table) + " mt=" + (table->metatable ? g.name.at(table->metatable) : std::string("-")) + " [";
    bool first = true;
    for (const auto& entry : table->entries) {
      if (!first) out += " ";
      first = false;
      out += value_text(entry.first) + "=" + value_text(entry.second);
    }
    out += "]\n";
  }
  for (Cell* cell : g.cells) out += g.name.at(cell) + " = " + value_text(cell->value) + "\n";
  return out;
}

std::string names_text(const std::set<Object*>& objects) {
  std::vector<std::string> names;
  for (Object* object : objects) names.push_back(g.name.at(object));
  std::sort(names.begin(), names.end());
  std::string out = "[";
  for (std::size_t i = 0; i < names.size(); i += 1) out += (i ? " " : "") + names[i];
  return out + "]";
}

struct Thrown {};

struct Node {
  bool block = false;
  std::string kind;  // block kind, or the operation name
  std::string end;   // block end
  std::vector<std::string> tokens;
  std::vector<Node> children;
};

// Parses lines from `pos`. Inside a block the parse stops at its "end" line and reports the end
// kind through `end_kind`; at top level it runs to the end of the input.
std::vector<Node> parse_lines(const std::vector<std::string>& lines, std::size_t& pos, bool inside,
                              std::string& end_kind) {
  std::vector<Node> nodes;
  while (pos < lines.size()) {
    std::istringstream stream(lines[pos]);
    std::vector<std::string> t;
    for (std::string token; stream >> token;) t.push_back(token);
    pos += 1;
    if (t.empty()) continue;
    if (t[0] == "end") {
      if (!inside) throw std::runtime_error("end without begin");
      end_kind = t.size() > 1 ? t[1] : "";
      return nodes;
    }
    Node node;
    if (t[0] == "begin") {
      node.block = true;
      node.kind = t.size() > 1 ? t[1] : "";
      node.children = parse_lines(lines, pos, true, node.end);
    } else {
      node.kind = t[0];
      node.tokens = t;
    }
    nodes.push_back(std::move(node));
  }
  if (inside) throw std::runtime_error("unterminated block");
  return nodes;
}

void apply(const Node& node) {
  const auto& t = node.tokens;
  const std::string& op = t[0];
  if (op == "table") {
    g.table_store.push_back(std::make_unique<Table>());
    Table* table = g.table_store.back().get();
    table->stamp = fresh();
    g.name[table] = t[1];
    g.table_by_name[t[1]] = table;
    g.tables.push_back(table);
  } else if (op == "fn") {
    g.function_store.push_back(std::make_unique<Function>());
    Function* function = g.function_store.back().get();
    function->name = t[1];
    g.name[function] = t[1];
    g.function_by_name[t[1]] = function;
  } else if (op == "cell") {
    g.cell_store.push_back(std::make_unique<Cell>());
    Cell* cell = g.cell_store.back().get();
    cell->stamp = fresh();
    cell->value = parse_value(t[2]);
    g.name[cell] = t[1];
    g.cell_by_name[t[1]] = cell;
    g.cells.push_back(cell);
  } else if (op == "set") {
    g.table_by_name.at(t[1])->set(parse_value(t[2]), parse_value(t[3]));
  } else if (op == "meta") {
    Table* mt = t[2] == "nil" ? nullptr : g.table_by_name.at(t[2]);
    g.table_by_name.at(t[1])->set_metatable(mt);
  } else if (op == "cellset") {
    Cell* cell = g.cell_by_name.at(t[1]);
    touch(cell->stamp, cell, std::nullopt);
    cell->value = parse_value(t[2]);
  } else {
    throw std::runtime_error("unknown op " + op);
  }
}

// Runs a list of nodes; the reports of blocks are appended to `out` as each block ends.
void run_all(const std::vector<Node>& nodes, std::string& out) {
  for (const Node& node : nodes) {
    if (!node.block) {
      apply(node);
      continue;
    }
    if (node.kind == "attempt") {
      Frame frame;
      bool threw = false;
      try {
        frame = attempt([&] {
          run_all(node.children, out);
          if (node.end == "throw") throw Thrown{};
        });
      } catch (const Thrown&) {
        threw = true;
      }
      if (threw) {
        out += "attempt threw\n";
      } else {
        if (node.end == "commit") commit(frame);
        if (node.end == "undo") undo(frame);
        out += "attempt ok\n";
      }
    } else if (node.kind == "witness") {
      Frame frame = witness([&] { run_all(node.children, out); });
      out += "witness escaped=" + std::string(frame.escaped ? "1" : "0") + " older=" + names_text(frame.older) + "\n";
    } else {
      Frame frame = record([&] { run_all(node.children, out); });
      out += "record writes=" + names_text(frame.writes) + "\n";
    }
  }
}

}  // namespace

int main() {
  std::vector<std::string> lines;
  for (std::string line; std::getline(std::cin, line);) lines.push_back(line);
  std::size_t pos = 0;
  std::string unused;
  const std::vector<Node> nodes = parse_lines(lines, pos, false, unused);
  for (const Node& node : nodes) {
    std::string out;
    run_all({node}, out);
    std::cout << out << state_text();
  }
  return 0;
}
