#include "tuples.hpp"

#include "predicates.hpp"
#include "scope.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

namespace prometheus {
namespace js {
namespace {

constexpr std::size_t kLimit = 8;  // src/flow.js aw.n

// src/flow.js aw.o: a positive integer index literal up to the limit, 0 otherwise.
std::size_t index_of(const JN* node) {
  if (!node || node->kind != JK::Number) return 0;
  const double value = node->num;
  if (!(value >= 1) || value != std::floor(value) || value > static_cast<double>(kLimit)) return 0;
  return static_cast<std::size_t>(value);
}

// src/flow.js aw.p: a table whose only entry is a positional item holding a multi-valued
// expression (call, method call or vararg). Returns the table, or null.
JN* packed_table(JN* expression) {
  if (!expression || expression->kind != JK::Table || expression->list.size() != 1) return nullptr;
  const JN& entry = *expression->list[0];
  if (entry.ekey || !entry.b) return nullptr;
  const JK kind = entry.b->kind;
  return (kind == JK::Call || kind == JK::MethodCall || kind == JK::Vararg) ? expression : nullptr;
}

// src/flow.js aw.q: every read of the binding is `t[k]` with a constant k in range and the index
// is not assigned to. Returns read-index -> k, or nothing.
std::optional<std::map<const JN*, std::size_t>> index_reads(const Binding& binding,
                                                             const std::map<const JN*, JN*>& parents) {
  std::map<const JN*, std::size_t> out;
  for (const JN* read : binding.reads) {
    const auto up = parents.find(read);
    if (up == parents.end()) return std::nullopt;
    const JN* index = up->second;
    if (index->kind != JK::Index || index->a.get() != read) return std::nullopt;
    const std::size_t k = index_of(index->b.get());
    if (!k) return std::nullopt;
    const auto owner = parents.find(index);
    if (owner != parents.end() && owner->second->kind == JK::Assignment) {
      const bool target = std::any_of(owner->second->list.begin(), owner->second->list.end(),
                                      [&](const NP& t) { return t.get() == index; });
      if (target) return std::nullopt;
    }
    out[index] = k;
  }
  if (out.empty()) return std::nullopt;
  return out;
}

struct Candidate {
  JN* declaration;
  JN* table;
  std::map<const JN*, std::size_t> reads;
  std::size_t highest;
};

}  // namespace

std::size_t unpack_tuples(JN& chunk) {
  const auto parents = parent_map(chunk);

  // src/flow.js aw.r: candidates in walk order, judged against the unchanged tree.
  std::vector<Candidate> found;
  std::function<void(JN&)> visit = [&](JN& node) {
    if (node.kind == JK::LocalDeclaration && node.names.size() == 1 && node.list.size() == 1 &&
        !node.bindings.empty()) {
      JN* table = packed_table(node.list[0].get());
      const Binding* binding = node.bindings[0];
      if (table && is_local(binding) && binding->writes.empty()) {
        if (auto reads = index_reads(*binding, parents)) {
          std::set<std::size_t> indices;
          std::size_t highest = 0;
          for (const auto& [index, k] : *reads) {
            indices.insert(k);
            highest = std::max(highest, k);
          }
          if (indices.size() == highest) found.push_back(Candidate{&node, table, *reads, highest});
        }
      }
    }
    for_each_child(node, [&](NP& child) { visit(*child); });
  };
  visit(chunk);
  if (found.empty()) return 0;

  // src/flow.js aw.s: the new names come from the chunk's spelling set, shared across candidates.
  std::set<S> taken = chunk_names(chunk);
  std::map<const JN*, S> spelled;  // read index node -> the name that replaces it
  for (Candidate& candidate : found) {
    JN& declaration = *candidate.declaration;
    std::vector<S> names{declaration.names[0]};
    for (std::size_t k = 2; k <= candidate.highest; ++k) names.push_back(fresh_name(taken, u"v"));
    for (const auto& [index, k] : candidate.reads) spelled[index] = names[k - 1];
    declaration.names = names;
    declaration.bindings.clear();
    NP call = std::move(candidate.table->list[0]->b);
    declaration.list.clear();  // frees the table
    declaration.list.push_back(std::move(call));
  }

  // The reads become names (src/flow.js `g` transform over the chunk, post-order).
  auto replace = [&](NP& slot) {
    if (slot->kind != JK::Index) return;
    const auto found_name = spelled.find(slot.get());
    if (found_name == spelled.end()) return;
    auto name = std::make_unique<JN>(JK::Name);
    name->str = found_name->second;
    slot = std::move(name);
  };
  for_each_child(chunk, [&](NP& child) { transform(child, replace); });
  return found.size();
}

}  // namespace js
}  // namespace prometheus
