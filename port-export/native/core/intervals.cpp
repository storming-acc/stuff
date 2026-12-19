#include "intervals.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <utility>

namespace prometheus {
namespace intervals {
namespace {

// A condition's bounds. An absent bound is the JS null.
struct Bound {
  std::optional<double> lo;
  std::optional<double> hi;
};

// JS `unparen` (flow.js module `ai`): strips parentheses.
const js::JN* unparen(const js::JN* node) {
  while (node && node->kind == js::JK::Paren) node = node->a.get();
  return node;
}

// JS `de` (module `m`): the binding of an unparenthesised Name, or null.
const js::Binding* binding_of(const js::JN* node) {
  const js::JN* inner = unparen(node);
  if (inner && inner->kind == js::JK::Name) return inner->binding;
  return nullptr;
}

// JS `h(condition, pos)`: the range that a comparison of `pos` with a number allows.
std::optional<Bound> condition_bound(const js::JN* condition, const js::Binding* pos) {
  const js::JN* expr = unparen(condition);
  if (!expr || expr->kind != js::JK::Binary) return std::nullopt;
  std::u16string op = expr->str;
  if (!(op == u"<" || op == u">" || op == u"<=" || op == u">=")) return std::nullopt;
  const js::JN* lhs = unparen(expr->a.get());
  const js::JN* rhs = unparen(expr->b.get());
  if (binding_of(lhs) != pos) {
    if (binding_of(rhs) != pos) return std::nullopt;
    // The counter is on the right: mirror the comparison (JS table `g`) and swap the operands.
    if (op == u"<") op = u">";
    else if (op == u">") op = u"<";
    else if (op == u"<=") op = u">=";
    else op = u"<=";
    std::swap(lhs, rhs);
  }
  if (!rhs || rhs->kind != js::JK::Number) return std::nullopt;
  double value = rhs->num;
  Bound bound;
  if (op == u"<") {
    bound.hi = value;
  } else if (op == u"<=") {
    bound.hi = value + 1;
  } else if (op == u">") {
    bound.lo = value + 1;
  } else {
    bound.lo = value;
  }
  return bound;
}

// JS `e(block, lo, hi)` inside `Ur`: descends into an if/elseif/else chain whose every
// condition compares the counter, otherwise records the block with its range.
void collect(const js::JN* block, double lo, double hi, const js::Binding* pos,
             std::vector<Interval>& out) {
  const auto& statements = block->list;
  if (statements.size() == 1 && statements[0]->kind == js::JK::If && statements[0]->els) {
    const js::JN& chain = *statements[0];
    std::vector<const js::JN*> conditions{chain.a.get()};
    std::vector<const js::JN*> bodies{chain.b.get()};
    for (const auto& clause : chain.elifs) {
      conditions.push_back(clause.first.get());
      bodies.push_back(clause.second.get());
    }
    std::vector<Bound> bounds;
    bool all = true;
    for (const js::JN* condition : conditions) {
      std::optional<Bound> bound = condition_bound(condition, pos);
      if (!bound) {
        all = false;
        break;
      }
      bounds.push_back(*bound);
    }
    if (all) {
      double d = lo;
      double h = hi;
      for (size_t k = 0; k < bounds.size(); ++k) {
        if (bounds[k].hi) {
          collect(bodies[k], d, std::min(h, *bounds[k].hi), pos, out);
          d = std::max(d, *bounds[k].hi);
        } else {
          collect(bodies[k], std::max(d, *bounds[k].lo), h, pos, out);
          h = std::min(h, *bounds[k].lo);
        }
      }
      collect(chain.els.get(), d, h, pos, out);
      return;
    }
  }
  Interval interval;
  interval.lo = lo;
  interval.hi = hi;
  interval.body = block;
  interval.index = out.size();
  out.push_back(interval);
}

std::string format_number(double value) {
  if (std::isinf(value)) return value < 0 ? "-Infinity" : "Infinity";
  if (value == std::floor(value) && std::fabs(value) < 9e15) {
    return std::to_string(static_cast<long long>(value));
  }
  char buffer[32];
  std::snprintf(buffer, sizeof buffer, "%.17g", value);
  return buffer;
}

}  // namespace

std::vector<Interval> collect_intervals(const js::JN& body, const js::Binding* pos) {
  std::vector<Interval> out;
  collect(&body, -std::numeric_limits<double>::infinity(),
          std::numeric_limits<double>::infinity(), pos, out);
  return out;
}

Assignment assign_intervals(std::vector<Interval>& intervals, const std::vector<double>& ids) {
  Assignment result;
  for (double id : ids) {
    size_t found = intervals.size();
    for (size_t i = 0; i < intervals.size(); ++i) {
      if (id >= intervals[i].lo && id < intervals[i].hi) {
        found = i;
        break;
      }
    }
    if (found == intervals.size()) {
      result.conflicts.push_back({id, "outside every interval"});
      continue;
    }
    Interval& interval = intervals[found];
    if (interval.id) {
      result.conflicts.push_back({id, "interval already taken by " + format_number(*interval.id)});
      continue;
    }
    interval.id = id;
    result.by_id[id] = found;
  }
  for (size_t i = 0; i < intervals.size(); ++i) {
    if (!intervals[i].id) result.dead.push_back(i);
  }
  return result;
}

}  // namespace intervals
}  // namespace prometheus
