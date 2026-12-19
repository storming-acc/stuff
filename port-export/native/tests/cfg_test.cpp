#include "../core/cfg.hpp"
#include "../core/parser.hpp"

#include <algorithm>
#include <cassert>
#include <string>

int main() {
  auto parsed = prometheus::parse(u"local x=0\nif flag then x=1 else x=2 end\nwhile x<3 do x+=1; if x==2 then continue end end\ndo return x end\nx=4");
  auto cfg = prometheus::build_cfg(*parsed.root);
  assert(cfg.entry < cfg.blocks.size() && cfg.exit < cfg.blocks.size());
  assert(cfg.reachable[cfg.entry] && cfg.reachable[cfg.exit]);
  auto& statements = parsed.root->children.front()->children;
  auto find_block = [&](prometheus::Node* node) -> const prometheus::BasicBlock& {
    auto it = std::find_if(cfg.blocks.begin(), cfg.blocks.end(), [&](const auto& block) { return block.statement == node; });
    assert(it != cfg.blocks.end());
    return *it;
  };
  const auto& branch = find_block(statements[1]->children[0].get());
  assert(branch.condition && branch.successors.size() == 2);
  const auto& last = find_block(statements.back().get());
  assert(!cfg.reachable[last.id]); // code after return is dead.
  bool saw_loop_header = false, saw_continue_backedge = false;
  for (const auto& block : cfg.blocks) {
    if (block.statement == statements[2].get() && block.condition) {
      saw_loop_header = true;
      assert(block.successors.size() == 2);
    }
    if (block.statement && block.statement->kind == prometheus::NodeKind::continue_stmt) {
      assert(block.successors.size() == 1);
      saw_continue_backedge = true;
    }
    for (auto successor : block.successors) {
      const auto& predecessors = cfg.blocks[successor].predecessors;
      assert(std::find(predecessors.begin(), predecessors.end(), block.id) != predecessors.end());
    }
  }
  assert(saw_loop_header && saw_continue_backedge);

  auto repeat = prometheus::parse(u"repeat local r=1 until r>0\nreturn r");
  auto repeat_cfg = prometheus::build_cfg(*repeat.root);
  const auto& loop = repeat.root->children.front()->children.front();
  bool condition_has_exit = false;
  for (const auto& block : repeat_cfg.blocks) {
    if (block.statement == loop->children[1].get()) {
      assert(block.condition && block.successors.size() == 2);
      condition_has_exit = true;
    }
  }
  assert(condition_has_exit);
}
