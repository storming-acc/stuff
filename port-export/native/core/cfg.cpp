#include "cfg.hpp"

#include <algorithm>
#include <limits>

namespace prometheus {
namespace {
constexpr std::size_t none = std::numeric_limits<std::size_t>::max();
struct LoopTargets { std::size_t break_to = none; std::size_t continue_to = none; };

class Builder {
 public:
  ControlFlowGraph run(Node& root) {
    graph_.exit = add(nullptr, false);
    Node* body = &root;
    if (root.kind == NodeKind::chunk && !root.children.empty()) body = root.children.front().get();
    else if (root.kind == NodeKind::function_expr && !root.children.empty()) body = root.children.back().get();
    graph_.entry = body->kind == NodeKind::block ? sequence(*body, graph_.exit, {}) : statement(*body, graph_.exit, {});
    graph_.reachable.assign(graph_.blocks.size(), false);
    visit(graph_.entry);
    for (auto& block : graph_.blocks) {
      for (auto next : block.successors) graph_.blocks[next].predecessors.push_back(block.id);
    }
    return std::move(graph_);
  }
 private:
  ControlFlowGraph graph_;
  std::size_t add(Node* node, bool condition, std::size_t true_successor = 0) {
    const auto id = graph_.blocks.size();
    graph_.blocks.push_back({id, node, condition, true_successor, {}, {}});
    return id;
  }
  void edge(std::size_t from, std::size_t to) {
    if (to == none) return;
    auto& out = graph_.blocks[from].successors;
    if (std::find(out.begin(), out.end(), to) == out.end()) out.push_back(to);
  }
  void visit(std::size_t id) {
    if (graph_.reachable[id]) return;
    graph_.reachable[id] = true;
    for (auto next : graph_.blocks[id].successors) visit(next);
  }
  std::size_t sequence(Node& block, std::size_t next, LoopTargets loop) {
    for (auto it = block.children.rbegin(); it != block.children.rend(); ++it) next = statement(**it, next, loop);
    return next;
  }
  std::size_t statement(Node& node, std::size_t next, LoopTargets loop) {
    switch (node.kind) {
      case NodeKind::do_stmt:
        return node.children.empty() ? next : sequence(*node.children[0], next, loop);
      case NodeKind::if_stmt: {
        std::size_t otherwise = next;
        const auto branches = node.arity;
        if (node.children.size() > branches * 2)
          otherwise = sequence(*node.children.back(), next, loop);
        for (std::size_t branch = branches; branch-- > 0;) {
          const auto condition = add(node.children[branch * 2].get(), true);
          const auto body = sequence(*node.children[branch * 2 + 1], next, loop);
          edge(condition, body);
          edge(condition, otherwise);
          otherwise = condition;
        }
        return otherwise;
      }
      case NodeKind::while_stmt: {
        const auto condition = add(node.children.empty() ? &node : node.children[0].get(), true);
        const LoopTargets inner{next, condition};
        const auto body = node.children.size() > 1 ? sequence(*node.children[1], condition, inner) : condition;
        edge(condition, body);
        edge(condition, next);
        return condition;
      }
      case NodeKind::repeat_stmt: {
        if (node.children.size() < 2) return next;
        const auto condition = add(node.children[1].get(), true, 1);
        const LoopTargets inner{next, condition};
        const auto body = sequence(*node.children[0], condition, inner);
        edge(condition, body);
        edge(condition, next);
        return body;
      }
      case NodeKind::numeric_for:
      case NodeKind::generic_for: {
        const auto header = add(&node, true);
        const LoopTargets inner{next, header};
        const auto body = node.children.empty() ? header : sequence(*node.children.back(), header, inner);
        edge(header, body);
        edge(header, next);
        return header;
      }
      case NodeKind::break_stmt: {
        const auto id = add(&node, false);
        edge(id, loop.break_to == none ? graph_.exit : loop.break_to);
        return id;
      }
      case NodeKind::continue_stmt: {
        const auto id = add(&node, false);
        edge(id, loop.continue_to == none ? graph_.exit : loop.continue_to);
        return id;
      }
      case NodeKind::return_stmt: {
        const auto id = add(&node, false);
        edge(id, graph_.exit);
        return id;
      }
      default: {
        const auto id = add(&node, false);
        edge(id, next);
        return id;
      }
    }
  }
};
}  // namespace

ControlFlowGraph build_cfg(Node& root) { return Builder().run(root); }
}  // namespace prometheus
