#include "pushed.hpp"

#include "mentions.hpp"
#include "predicates.hpp"
#include "scope.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

namespace prometheus {
namespace js {
namespace {

// src/flow.js au.ad: every Name that refers to a binding, with the block path (outermost first)
// shared by all of them. The path is the deepest block that contains every mention.
struct Sites {
  std::vector<JN*> nodes;
  std::vector<JN*> path;
};
using SiteMap = std::map<const Binding*, Sites>;

void collect_sites(JN& node, std::vector<JN*>& stack, SiteMap& sites) {
  if (node.kind == JK::Block) stack.push_back(&node);
  if (node.kind == JK::Name && node.binding) {
    const auto found = sites.find(node.binding);
    if (found == sites.end()) {
      sites.emplace(node.binding, Sites{{&node}, stack});
    } else {
      found->second.nodes.push_back(&node);
      auto& path = found->second.path;
      std::size_t common = 0;
      while (common < path.size() && common < stack.size() && path[common] == stack[common]) common += 1;
      path.resize(common);
    }
  }
  for_each_child(node, [&](NP& child) { collect_sites(*child, stack, sites); });
  if (node.kind == JK::Block) stack.pop_back();
}

// src/flow.js au.ac: the blocks under `root` that are not inside a function.
void reachable_blocks(JN& node, std::set<const JN*>& out) {
  if (node.kind == JK::Function) return;
  if (node.kind == JK::Block) out.insert(&node);
  for_each_child(node, [&](NP& child) { reachable_blocks(*child, out); });
}

struct Candidate {
  JN* declaration;   // the bare `local x ...` statement in `block`
  Binding* binding;  // x
  JN* target;        // the nested block that holds every mention of x
  std::size_t at;    // statement index in `target` of the first mention (the assignment)
};

// src/flow.js au.ae: the candidates declared by the bare locals of one block.
std::vector<Candidate> candidates(JN& block, const SiteMap& sites, std::map<const JN*, Mentions>& inside,
                                  std::optional<std::set<const JN*>>& reachable) {
  std::vector<Candidate> out;
  for (NP& statement : block.list) {
    JN& declaration = *statement;
    if (declaration.kind != JK::LocalDeclaration || !declaration.list.empty()) continue;
    for (Binding* binding : declaration.bindings) {
      if (!is_local(binding)) continue;
      const auto site = sites.find(binding);
      if (site == sites.end() || site->second.path.empty()) continue;
      JN* target = site->second.path.back();
      if (target == &block) continue;
      if (!reachable) {
        reachable.emplace();
        reachable_blocks(block, *reachable);
      }
      if (!reachable->count(target)) continue;
      auto cached = inside.find(target);
      if (cached == inside.end()) cached = inside.emplace(target, mentions_of(*target, true)).first;
      const auto list = cached->second.find(binding);
      if (list == cached->second.end() || list->second.empty()) continue;
      // Every mention of the binding must be inside the target (none in a function there).
      std::size_t counted = 0;
      for (const Mention& mention : list->second) counted += mention.nodes.size();
      if (counted != site->second.nodes.size()) continue;
      const Mention& first = list->second.front();
      const JN& store = *target->list[first.at];
      if (store.kind != JK::Assignment || first.nodes.size() != 1) continue;
      // The first mention must be the only mention in the statement, and a bare assignment target.
      const bool is_target = std::any_of(store.list.begin(), store.list.end(), [&](const NP& t) {
        return bare(t.get()) == first.nodes[0];
      });
      if (!is_target) continue;
      out.push_back(Candidate{&declaration, binding, target, first.at});
    }
  }
  return out;
}

// Removes `binding` from a LocalDeclaration's names and bindings (src/flow.js af, `indexOf` splice).
void detach_name(JN& declaration, const Binding* binding) {
  const auto index = std::find(declaration.names.begin(), declaration.names.end(), binding->name);
  if (index == declaration.names.end()) return;
  const auto position = static_cast<std::size_t>(index - declaration.names.begin());
  declaration.names.erase(index);
  if (position < declaration.bindings.size()) declaration.bindings.erase(declaration.bindings.begin() + position);
}

}  // namespace

std::size_t push_declarations(JN& chunk) {
  SiteMap sites;
  std::vector<JN*> stack;
  collect_sites(chunk, stack, sites);

  // Every block's candidates, collected before the tree changes (src/flow.js collects all first).
  std::vector<Candidate> all;
  std::map<const JN*, Mentions> inside;
  std::optional<std::set<const JN*>> reachable;
  std::function<void(JN&)> visit = [&](JN& node) {
    if (node.kind == JK::Block) {
      for (Candidate& candidate : candidates(node, sites, inside, reachable)) all.push_back(candidate);
    }
    for_each_child(node, [&](NP& child) { visit(*child); });
  };
  visit(chunk);
  if (all.empty()) return 0;

  // Group by target block, then by statement index (src/flow.js `g` and `b`).
  std::vector<JN*> order;
  std::map<JN*, std::map<std::size_t, std::vector<Candidate*>>> groups;
  for (Candidate& candidate : all) {
    if (!groups.count(candidate.target)) order.push_back(candidate.target);
    groups[candidate.target][candidate.at].push_back(&candidate);
  }

  std::size_t count = 0;
  for (JN* target : order) {
    // The new declarations, keyed by the statement they go in front of.
    std::map<const JN*, std::vector<NP>> before;
    for (auto& [at, members] : groups[target]) {
      auto declaration = std::make_unique<JN>(JK::LocalDeclaration);
      JN* replacement = declaration.get();
      for (Candidate* candidate : members) {
        declaration->names.push_back(candidate->binding->name);
        declaration->bindings.push_back(candidate->binding);
      }
      for (Candidate* candidate : members) {
        detach_name(*candidate->declaration, candidate->binding);
        candidate->binding->declaration = replacement;
        candidate->binding->initializer = replacement;
        count += 1;
      }
      before[target->list[at].get()].push_back(std::move(declaration));
    }
    std::vector<NP> rebuilt;
    for (NP& statement : target->list) {
      const auto found = before.find(statement.get());
      if (found != before.end()) {
        for (NP& declaration : found->second) rebuilt.push_back(std::move(declaration));
      }
      rebuilt.push_back(std::move(statement));
    }
    target->list = std::move(rebuilt);
  }
  return count;
}

}  // namespace js
}  // namespace prometheus
