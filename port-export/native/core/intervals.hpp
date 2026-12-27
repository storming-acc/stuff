#pragma once

// Port of the interval helpers of src/flow.js module `ab` (03-str, flow.js 5479-5582).
// `collect_intervals` (JS `Ur`) splits a decoder dispatch block into the value ranges of one
// counter binding, following `if` chains whose conditions compare that binding with a number.
// `assign_intervals` (JS `Wr`) gives each block id to the first interval that contains it.

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "js_ast.hpp"
#include "scope.hpp"

namespace prometheus {
namespace intervals {

// A half-open range [lo, hi) of counter values. Infinite bounds are stored as +/-infinity.
struct Interval {
  double lo = 0;
  double hi = 0;
  const js::JN* body = nullptr;  // the Block whose statements the range guards
  std::optional<double> id;      // the block id assigned by assign_intervals
  size_t index = 0;              // position in the collected list
};

struct Conflict {
  double id = 0;
  std::string reason;
};

struct Assignment {
  std::map<double, size_t> by_id;  // id -> index into the interval list (JS `He`)
  std::vector<size_t> dead;        // intervals that received no id (JS `dead`)
  std::vector<Conflict> conflicts;
};

// JS `Ur(container)`: `body` is container.dispatch.body and `pos` is container.pos (the counter
// binding, or null when the container has none).
std::vector<Interval> collect_intervals(const js::JN& body, const js::Binding* pos);

// JS `Wr(intervals, ids)`: mutates the intervals' `id` fields and reports the result.
Assignment assign_intervals(std::vector<Interval>& intervals, const std::vector<double>& ids);

}  // namespace intervals
}  // namespace prometheus
