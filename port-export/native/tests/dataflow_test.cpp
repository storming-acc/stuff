#include "../core/cfg.hpp"
#include "../core/dataflow.hpp"
#include "../core/parser.hpp"
#include "../core/resolver.hpp"

#include <algorithm>
#include <cassert>
#include <string>

int main() {
  auto parsed = prometheus::parse(u"local x=2\nlocal y=x+3\nif flag then x=4 else x=4 end\nreturn y+x");
  auto resolution = prometheus::resolve(*parsed.root);
  auto cfg = prometheus::build_cfg(*parsed.root);
  const auto result = prometheus::constant_propagation(cfg, resolution);
  assert(result.iterations < 100);
  assert(resolution.bindings.size() == 3);
  const auto x = resolution.bindings[0].id;
  const auto y = resolution.bindings[1].id;
  const auto& statements = parsed.root->children.front()->children;
  const auto return_block = std::find_if(cfg.blocks.begin(), cfg.blocks.end(), [&](const auto& block) {
    return block.statement == statements.back().get();
  });
  assert(return_block != cfg.blocks.end() && result.reachable[return_block->id]);
  assert(result.in[return_block->id][x].kind == prometheus::ValueKind::number);
  assert(result.in[return_block->id][x].number == 4);
  assert(result.in[return_block->id][y].kind == prometheus::ValueKind::number);
  assert(result.in[return_block->id][y].number == 5);

  auto differing = prometheus::parse(u"local x=0\nif flag then x=1 else x=2 end\nreturn x");
  auto differing_resolution = prometheus::resolve(*differing.root);
  auto differing_cfg = prometheus::build_cfg(*differing.root);
  const auto differing_result = prometheus::constant_propagation(differing_cfg, differing_resolution);
  const auto& differing_return = differing.root->children.front()->children.back();
  auto block = std::find_if(differing_cfg.blocks.begin(), differing_cfg.blocks.end(), [&](const auto& candidate) {
    return candidate.statement == differing_return.get();
  });
  assert(block != differing_cfg.blocks.end());
  assert(differing_result.in[block->id][0].kind == prometheus::ValueKind::unknown);

  auto unreachable = prometheus::parse(u"local x=1\ndo return x end\nx=2");
  auto unreachable_resolution = prometheus::resolve(*unreachable.root);
  auto unreachable_cfg = prometheus::build_cfg(*unreachable.root);
  const auto unreachable_result = prometheus::constant_propagation(unreachable_cfg, unreachable_resolution);
  const auto& dead = unreachable.root->children.front()->children.back();
  auto dead_block = std::find_if(unreachable_cfg.blocks.begin(), unreachable_cfg.blocks.end(), [&](const auto& candidate) {
    return candidate.statement == dead.get();
  });
  assert(dead_block != unreachable_cfg.blocks.end() && !unreachable_result.reachable[dead_block->id]);

  auto truth = prometheus::parse(u"local zero=0\nlocal flag=not zero\nreturn flag");
  auto truth_resolution = prometheus::resolve(*truth.root);
  auto truth_cfg = prometheus::build_cfg(*truth.root);
  const auto truth_result = prometheus::constant_propagation(truth_cfg, truth_resolution);
  const auto& truth_return = truth.root->children.front()->children.back();
  auto truth_block = std::find_if(truth_cfg.blocks.begin(), truth_cfg.blocks.end(), [&](const auto& candidate) {
    return candidate.statement == truth_return.get();
  });
  assert(truth_block != truth_cfg.blocks.end());
  assert(truth_result.in[truth_block->id][1].kind == prometheus::ValueKind::boolean);
  assert(!truth_result.in[truth_block->id][1].boolean); // zero is truthy in Lua.
}
