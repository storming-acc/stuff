#include "propagate.hpp"

#include "positions.hpp"
#include "predicates.hpp"
#include "scope.hpp"

#include <functional>
#include <memory>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace prometheus {
namespace js {
namespace {

// Visits every node in preorder (src/flow.js walk with an enter callback).
template <class F>
void visit_all(JN& node, F& enter) {
  enter(node);
  for_each_child(node, [&](NP& child) {
    if (child) visit_all(*child, enter);
  });
}

// src/flow.js ar: the declarations and writes of one local binding.
struct Record {
  std::size_t count = 0;   // declarations and writes
  std::size_t bare = 0;    // declarations with no value
  std::size_t valued = 0;  // writes with a value
  JN* value = nullptr;     // the last valued write
  JN* at = nullptr;        // the statement of that write
};

// A copy of a literal node (src/flow.js `{...b}`): literals have no children.
NP copy_literal(const JN& literal) {
  NP out = std::make_unique<JN>(literal.kind);
  out->str = literal.str;
  out->num = literal.num;
  return out;
}

bool is_literal_kind(JK kind) {
  return kind == JK::Nil || kind == JK::True || kind == JK::False || kind == JK::Number || kind == JK::String;
}

// src/flow.js aq: the nodes that are the base of an index, a call or a method call.
std::set<const JN*> call_bases(JN& chunk) {
  std::set<const JN*> bases;
  auto enter = [&](JN& node) {
    if (node.kind == JK::Index || node.kind == JK::Call || node.kind == JK::MethodCall) {
      if (node.a) bases.insert(node.a.get());
    }
  };
  visit_all(chunk, enter);
  return bases;
}

// Replaces the reads of propagated bindings with a copy of the literal (src/flow.js transform).
void substitute(NP& slot, const std::map<const Binding*, JN*>& values, const std::set<const JN*>& writes,
                std::size_t& replaced) {
  if (slot && slot->kind == JK::Name && slot->binding && !writes.count(slot.get())) {
    const auto found = values.find(slot->binding);
    if (found != values.end()) {
      NP copy = copy_literal(*found->second);
      slot = std::move(copy);
      replaced += 1;
      return;
    }
  }
  if (!slot) return;
  for_each_child(*slot, [&](NP& child) { substitute(child, values, writes, replaced); });
}

}  // namespace

std::size_t propagate_literals(JN& chunk) {
  // Phase 1: count the declarations and writes of each local.
  std::map<const Binding*, Record> records;
  auto note = [&](const Binding* binding, JN* value, JN* at, bool bare) {
    if (!is_local(binding)) return;
    Record& record = records[binding];
    record.count += 1;
    if (value) {
      record.valued += 1;
      record.value = value;
      record.at = at;
    } else if (bare) {
      record.bare += 1;
    }
  };
  auto enter = [&](JN& node) {
    if (node.kind == JK::LocalDeclaration) {
      const bool same = node.list.size() == node.names.size();
      for (std::size_t i = 0; i < node.bindings.size(); ++i) {
        note(node.bindings[i], same ? node.list[i].get() : nullptr, &node, node.list.empty());
      }
    } else if (node.kind == JK::Assignment) {
      const bool same = node.list.size() == node.list2.size();
      for (std::size_t i = 0; i < node.list.size(); ++i) {
        JN* target = node.list[i].get();
        if (target && target->kind == JK::Name) {
          note(target->binding, same ? node.list2[i].get() : nullptr, &node, false);
        }
      }
    } else if (node.kind == JK::LocalFunction || node.kind == JK::NumericFor) {
      note(node.binding, nullptr, &node, false);
    } else if (node.kind == JK::GenericFor || node.kind == JK::Function) {
      for (const Binding* binding : node.bindings) note(binding, nullptr, &node, false);
    }
  };
  visit_all(chunk, enter);

  // Phase 2: single-write locals whose value is a local name are aliases of that local.
  std::map<const JN*, const Binding*> alias;
  for (const auto& [binding, record] : records) {
    if (!record.value || record.valued != 1 || record.bare + 1 != record.count) continue;
    JN* value = bare(record.value);
    if (value && value->kind == JK::Name && is_local(value->binding) && value->binding != binding) {
      alias[value] = binding;
    }
  }

  // The reads of a binding, through its aliases (src/flow.js l).
  std::function<std::vector<JN*>(const Binding*, std::set<const Binding*>&)> chain =
      [&](const Binding* binding, std::set<const Binding*>& seen) {
        std::vector<JN*> out;
        for (JN* read : binding->reads) {
          const auto found = alias.find(read);
          if (found != alias.end() && !seen.count(found->second)) {
            seen.insert(found->second);
            const auto deeper = chain(found->second, seen);
            out.insert(out.end(), deeper.begin(), deeper.end());
          } else {
            out.push_back(read);
          }
        }
        return out;
      };

  // Phase 3: choose the bindings whose literal value can replace their reads.
  std::optional<Positions> positions;
  std::optional<std::set<const JN*>> bases;
  std::map<const Binding*, JN*> values;
  for (const auto& [binding, record] : records) {
    if (!record.value || record.valued != 1 || !is_literal_kind(record.value->kind)) continue;
    if (record.value->kind == JK::Vararg) continue;
    if (binding->reads.empty()) continue;
    if (record.count != 1) {
      if (record.bare + 1 != record.count) continue;
      if (!positions) positions.emplace(chunk);
      bool all_after = true;
      for (JN* read : binding->reads) {
        if (!positions->precedes(record.at, read)) {
          all_after = false;
          break;
        }
      }
      if (!all_after) continue;
    }
    std::set<const Binding*> seen{binding};
    const auto reads = chain(binding, seen);
    if (reads.size() > 1) {
      if (!bases) bases = call_bases(chunk);
      bool based = false;
      for (const JN* read : reads) {
        if (bases->count(read)) {
          based = true;
          break;
        }
      }
      if (based) continue;
    }
    values[binding] = record.value;
  }
  if (values.empty()) return 0;

  // Phase 4: the write nodes of the chosen bindings are kept; every other read becomes a literal.
  std::set<const JN*> writes;
  for (const auto& entry : values) {
    for (JN* write : entry.first->writes) writes.insert(write);
  }
  std::size_t replaced = 0;
  for_each_child(chunk, [&](NP& child) { substitute(child, values, writes, replaced); });
  return replaced;
}

}  // namespace js
}  // namespace prometheus
