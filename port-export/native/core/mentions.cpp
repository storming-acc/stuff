#include "mentions.hpp"

namespace prometheus {
namespace js {
namespace {

void collect(JN& node, std::size_t at, bool skip_functions, Mentions& out) {
  if (skip_functions && node.kind == JK::Function) return;
  if (node.kind == JK::Name && node.binding) {
    auto& list = out[node.binding];
    if (!list.empty() && list.back().at == at) {
      list.back().nodes.push_back(&node);
    } else {
      list.push_back(Mention{at, {&node}});
    }
  }
  for_each_child(node, [&](NP& child) { collect(*child, at, skip_functions, out); });
}

}  // namespace

Mentions mentions_of(JN& block, bool skip_functions) {
  Mentions out;
  for (std::size_t f = 0; f < block.list.size(); ++f) collect(*block.list[f], f, skip_functions, out);
  return out;
}

const Mention* next_mention(const Mentions& mentions, const Binding* binding, std::size_t after) {
  const auto found = mentions.find(binding);
  if (found == mentions.end()) return nullptr;
  for (const Mention& mention : found->second) {
    if (mention.at > after) return &mention;
  }
  return nullptr;
}

}  // namespace js
}  // namespace prometheus
