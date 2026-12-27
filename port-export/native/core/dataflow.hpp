#pragma once

#include "cfg.hpp"
#include "resolver.hpp"

#include <cstdint>
#include <vector>

namespace prometheus {

enum class ValueKind : std::uint8_t { unknown, number, boolean, nil };
struct AbstractValue {
  ValueKind kind = ValueKind::unknown;
  double number = 0;
  bool boolean = false;
  static AbstractValue numeric(double value) { return {ValueKind::number, value, false}; }
  static AbstractValue truth(bool value) { return {ValueKind::boolean, 0, value}; }
  static AbstractValue nil() { return {ValueKind::nil, 0, false}; }
  bool operator==(const AbstractValue& other) const;
  bool operator!=(const AbstractValue& other) const { return !(*this == other); }
};

struct DataflowResult {
  std::vector<std::vector<AbstractValue>> in;
  std::vector<std::vector<AbstractValue>> out;
  std::vector<bool> reachable;
  std::size_t iterations = 0;
};

// Intraprocedural forward constant propagation over a resolved CFG. It is a
// conservative analysis only; it does not rewrite source or emulate calls.
DataflowResult constant_propagation(const ControlFlowGraph& cfg, const Resolution& resolution);

}  // namespace prometheus
