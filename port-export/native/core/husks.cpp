#include "husks.hpp"

#include <functional>
#include <memory>
#include <vector>

namespace prometheus {
namespace js {

std::size_t drop_husks(JN& chunk) {
  std::size_t removed = 0;
  // Pre-order over blocks, as the reference's walk: each block's statements are filtered when it is
  // entered, and the children are visited afterwards.
  std::function<void(JN&)> visit = [&](JN& node) {
    if (node.kind == JK::Block) {
      std::vector<NP> kept;
      kept.reserve(node.list.size());
      for (NP& statement : node.list) {
        if (statement->kind == JK::LocalDeclaration && statement->names.empty()) {
          removed += 1;
        } else {
          kept.push_back(std::move(statement));
        }
      }
      node.list = std::move(kept);
    }
    for_each_child(node, [&](NP& child) { visit(*child); });
  };
  visit(chunk);
  return removed;
}

}  // namespace js
}  // namespace prometheus
