#include "moved.hpp"

#include "mentions.hpp"
#include "predicates.hpp"
#include "scope.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <memory>
#include <vector>

namespace prometheus {
namespace js {
namespace {

// src/flow.js au.al: no Name node in the subtree has this spelling (functions included).
bool no_name_spelled(JN& root, const S& name) {
  if (root.kind == JK::Name && root.str == name) return false;
  bool clear = true;
  for_each_child(root, [&](NP& child) {
    if (clear) clear = no_name_spelled(*child, name);
  });
  return clear;
}

struct Slide {
  Binding* binding;
  JN* declaration;  // the bare `local` statement that gives up the name
};

// src/flow.js au.z: the declarations of one block, grouped by the statement they slide down to.
std::map<std::size_t, std::vector<Slide>> slides_of(JN& block) {
  std::map<std::size_t, std::vector<Slide>> out;
  std::optional<Mentions> mentions;
  for (std::size_t g = 0; g < block.list.size(); ++g) {
    JN& declaration = *block.list[g];
    if (declaration.kind != JK::LocalDeclaration || !declaration.list.empty()) continue;
    for (Binding* binding : declaration.bindings) {
      if (!is_local(binding)) continue;
      if (!mentions) mentions = mentions_of(block, false);
      const Mention* next = next_mention(*mentions, binding, g);
      if (!next || next->at == g + 1) continue;
      bool clear = true;
      for (std::size_t a = g + 1; a < next->at && clear; ++a) {
        clear = no_name_spelled(*block.list[a], binding->name);
      }
      if (!clear) continue;
      out[next->at].push_back(Slide{binding, &declaration});
    }
  }
  return out;
}

}  // namespace

std::size_t slide_declarations(JN& chunk) {
  std::size_t count = 0;
  // Pre-order over blocks, as the reference's walk: each block is rewritten when it is entered.
  std::function<void(JN&)> visit = [&](JN& node) {
    if (node.kind == JK::Block) {
      const auto groups = slides_of(node);
      if (!groups.empty()) {
        std::vector<NP> rebuilt;
        for (std::size_t f = 0; f < node.list.size(); ++f) {
          const auto found = groups.find(f);
          if (found != groups.end()) {
            auto declaration = std::make_unique<JN>(JK::LocalDeclaration);
            for (const Slide& slide : found->second) {
              declaration->names.push_back(slide.binding->name);
              declaration->bindings.push_back(slide.binding);
            }
            JN* replacement = declaration.get();
            for (const Slide& slide : found->second) {
              JN& old = *slide.declaration;
              const auto index = std::find(old.names.begin(), old.names.end(), slide.binding->name);
              if (index != old.names.end()) {
                const auto position = static_cast<std::size_t>(index - old.names.begin());
                old.names.erase(index);
                if (position < old.bindings.size()) old.bindings.erase(old.bindings.begin() + position);
              }
              slide.binding->declaration = replacement;
              slide.binding->initializer = replacement;
              count += 1;
            }
            rebuilt.push_back(std::move(declaration));
          }
          rebuilt.push_back(std::move(node.list[f]));
        }
        node.list = std::move(rebuilt);
      }
    }
    for_each_child(node, [&](NP& child) { visit(*child); });
  };
  visit(chunk);
  return count;
}

}  // namespace js
}  // namespace prometheus
