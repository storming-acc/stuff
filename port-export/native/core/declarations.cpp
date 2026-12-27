#include "declarations.hpp"

#include "mentions.hpp"
#include "predicates.hpp"
#include "scope.hpp"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace prometheus {
namespace js {
namespace {


struct Target {
  Binding* binding;
  JN* declaration;   // the bare `local x` statement
  JN* target;        // the Name node that the assignment writes
};

// One assignment and the declared names that it takes over (src/flow.js au.u).
struct Group {
  std::size_t at;
  std::vector<Target> targets;
};

// src/flow.js au.u: the candidates of a block, grouped by the assignment they sink into, in the
// order the reference inserts them.
std::vector<Group> candidates(JN& block) {
  std::vector<Group> out;
  std::optional<Mentions> mentions;
  for (std::size_t g = 0; g < block.list.size(); ++g) {
    JN& declaration = *block.list[g];
    if (declaration.kind != JK::LocalDeclaration || !declaration.list.empty()) continue;
    for (Binding* binding : declaration.bindings) {
      if (!is_local(binding)) continue;
      if (!mentions) mentions = mentions_of(block);
      const Mention* first = next_mention(*mentions, binding, g);
      if (!first) continue;
      JN& statement = *block.list[first->at];
      if (statement.kind != JK::Assignment) continue;
      std::vector<const JN*> targets;
      for (const auto& target : statement.list) targets.push_back(bare(target.get()));
      std::vector<JN*> writes;
      for (JN* node : first->nodes) {
        if (std::find(targets.begin(), targets.end(), node) != targets.end()) writes.push_back(node);
      }
      if (writes.size() != first->nodes.size() || writes.size() != 1) continue;
      auto group = std::find_if(out.begin(), out.end(), [&](const Group& item) { return item.at == first->at; });
      if (group == out.end()) {
        out.push_back(Group{first->at, {}});
        group = out.end() - 1;
      }
      group->targets.push_back(Target{binding, &declaration, writes[0]});
    }
  }
  return out;
}

class Sinker {
 public:
  std::size_t count = 0;

  void visit(JN& node) {
    if (node.kind == JK::Block) sink_block(node);
    for_each_child(node, [&](NP& child) { visit(*child); });
  }

 private:
  // Nodes replaced by the rewrite. Binding write lists stay consistent, but keeping them alive
  // mirrors the other passes and costs nothing.
  std::vector<NP> retired;

  void sink_block(JN& block) {
    for (const Group& group : candidates(block)) {
      JN& statement = *block.list[group.at];
      std::vector<const JN*> targets;
      for (const auto& target : statement.list) targets.push_back(bare(target.get()));
      if (targets.size() != group.targets.size()) continue;
      std::vector<const Target*> ordered;
      bool complete = true;
      for (const JN* target : targets) {
        const auto found = std::find_if(group.targets.begin(), group.targets.end(),
                                        [&](const Target& item) { return item.target == target; });
        if (found == group.targets.end()) {
          complete = false;
          break;
        }
        ordered.push_back(&*found);
      }
      if (!complete) continue;

      auto declaration = std::make_unique<JN>(JK::LocalDeclaration);
      for (const Target* item : ordered) {
        declaration->names.push_back(item->binding->name);
        declaration->bindings.push_back(item->binding);
      }
      declaration->list = std::move(statement.list2);
      JN* replacement = declaration.get();
      retired.push_back(std::move(block.list[group.at]));
      block.list[group.at] = std::move(declaration);

      for (const Target* item : ordered) {
        JN& old = *item->declaration;
        const auto index = std::find(old.names.begin(), old.names.end(), item->binding->name);
        if (index != old.names.end()) {
          const auto position = static_cast<std::size_t>(index - old.names.begin());
          old.names.erase(index);
          if (position < old.bindings.size()) old.bindings.erase(old.bindings.begin() + position);
        }
        item->binding->declaration = replacement;
        item->binding->initializer = replacement;
        auto& writes = item->binding->writes;
        const auto write = std::find(writes.begin(), writes.end(), item->target);
        if (write != writes.end()) writes.erase(write);
        count += 1;
      }
    }
  }
};

}  // namespace

std::size_t sink_declarations(JN& chunk) {
  Sinker pass;
  pass.visit(chunk);
  return pass.count;
}

}  // namespace js
}  // namespace prometheus
