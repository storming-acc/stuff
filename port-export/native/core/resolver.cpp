#include "resolver.hpp"

#include <limits>
#include <stdexcept>

namespace prometheus {
namespace {
constexpr std::size_t none = std::numeric_limits<std::size_t>::max();

class Resolver {
 public:
  Resolution run(Node& root) {
    make_scope(none);
    if (root.kind == NodeKind::chunk && !root.children.empty()) block(*root.children.front(), 0, false);
    else block(root, 0, false);
    return std::move(result_);
  }
 private:
  Resolution result_;
  std::vector<std::unordered_map<std::u16string, std::size_t>> names_;

  std::size_t make_scope(std::size_t parent) {
    const auto id = result_.scopes.size();
    result_.scopes.push_back({id, parent, {}});
    names_.emplace_back();
    return id;
  }
  std::size_t child_scope(std::size_t parent) { return make_scope(parent); }
  std::size_t declare(Node& name, std::size_t scope) {
    const auto id = result_.bindings.size();
    name.binding_id = id;
    name.scope_id = scope;
    result_.bindings.push_back({id, name.text, scope, &name, {}, {}});
    result_.scopes[scope].bindings.push_back(id);
    names_[scope][name.text] = id;
    return id;
  }
  std::size_t lookup(std::u16string_view name, std::size_t scope) const {
    for (std::size_t s = scope; s != none; s = result_.scopes[s].parent) {
      const auto found = names_[s].find(std::u16string(name));
      if (found != names_[s].end()) return found->second;
    }
    return none;
  }
  void read(Node& name, std::size_t scope) {
    name.scope_id = scope;
    const auto id = lookup(name.text, scope);
    name.binding_id = id;
    if (id == none) ++result_.global_reads;
    else result_.bindings[id].reads.push_back(&name);
  }
  void write_name(Node& name, std::size_t scope) {
    name.scope_id = scope;
    const auto id = lookup(name.text, scope);
    name.binding_id = id;
    if (id == none) ++result_.global_writes;
    else result_.bindings[id].writes.push_back(&name);
  }
  void block(Node& node, std::size_t parent, bool create) {
    const auto scope = create ? child_scope(parent) : parent;
    node.scope_id = scope;
    for (auto& statement : node.children) statement_node(*statement, scope);
  }
  void function(Node& fn, std::size_t parent) {
    const auto scope = child_scope(parent);
    fn.scope_id = scope;
    const auto count = fn.arity;
    for (std::size_t i = 0; i < count && i < fn.children.size(); ++i) {
      Node& parameter = *fn.children[i];
      parameter.scope_id = scope;
      if (parameter.kind == NodeKind::name) declare(parameter, scope);
    }
    if (!fn.children.empty() && fn.children.back()->kind == NodeKind::block)
      block(*fn.children.back(), scope, false);
  }
  void target(Node& node, std::size_t scope) {
    if (node.kind == NodeKind::name) { write_name(node, scope); return; }
    // Indexed/member assignment reads the base and index, but the property
    // spelling itself is a key rather than a local variable use.
    expression(node, scope);
  }
  void expression(Node& node, std::size_t scope) {
    node.scope_id = scope;
    switch (node.kind) {
      case NodeKind::name: read(node, scope); return;
      case NodeKind::function_expr: function(node, scope); return;
      case NodeKind::member:
        if (!node.children.empty()) expression(*node.children[0], scope);
        return;
      case NodeKind::field:
        if (node.children.size() > 1) {
          if (node.text != u"named") expression(*node.children[0], scope);
          expression(*node.children[1], scope);
        }
        return;
      case NodeKind::table:
      case NodeKind::array_field:
      case NodeKind::index:
      case NodeKind::call:
      case NodeKind::method_call:
      case NodeKind::unary:
      case NodeKind::binary:
      case NodeKind::if_expr:
      case NodeKind::type_cast:
      case NodeKind::paren:
        for (auto& child : node.children) expression(*child, scope);
        return;
      default: return;
    }
  }
  void statement_node(Node& stmt, std::size_t scope) {
    stmt.scope_id = scope;
    switch (stmt.kind) {
      case NodeKind::local_decl: {
        const auto count = stmt.arity;
        for (std::size_t i = count; i < stmt.children.size(); ++i) expression(*stmt.children[i], scope);
        for (std::size_t i = 0; i < count; ++i) declare(*stmt.children[i], scope);
        return;
      }
      case NodeKind::local_function:
        if (!stmt.children.empty()) declare(*stmt.children[0], scope);
        if (stmt.children.size() > 1) function(*stmt.children[1], scope);
        return;
      case NodeKind::function_decl:
        if (!stmt.children.empty()) function(*stmt.children.back(), scope);
        return;
      case NodeKind::assignment:
        for (std::size_t i = 0; i < stmt.arity; ++i) target(*stmt.children[i], scope);
        for (std::size_t i = stmt.arity; i < stmt.children.size(); ++i) expression(*stmt.children[i], scope);
        return;
      case NodeKind::call_stmt:
      case NodeKind::return_stmt:
        for (auto& child : stmt.children) expression(*child, scope);
        return;
      case NodeKind::do_stmt:
        if (!stmt.children.empty()) block(*stmt.children[0], scope, true);
        return;
      case NodeKind::while_stmt:
        if (!stmt.children.empty()) expression(*stmt.children[0], scope);
        if (stmt.children.size() > 1) block(*stmt.children[1], scope, true);
        return;
      case NodeKind::repeat_stmt:
        if (!stmt.children.empty()) {
          const auto repeat_scope = child_scope(scope);
          block(*stmt.children[0], repeat_scope, false);
          if (stmt.children.size() > 1) expression(*stmt.children[1], repeat_scope);
        }
        return;
      case NodeKind::if_stmt: {
        const auto branches = stmt.arity;
        for (std::size_t i = 0; i < branches; ++i) {
          expression(*stmt.children[2 * i], scope);
          block(*stmt.children[2 * i + 1], scope, true);
        }
        if (stmt.children.size() > branches * 2) block(*stmt.children.back(), scope, true);
        return;
      }
      case NodeKind::numeric_for: {
        if (stmt.children.size() < 2) return;
        for (std::size_t i = 1; i + 1 < stmt.children.size(); ++i) expression(*stmt.children[i], scope);
        const auto loop_scope = child_scope(scope);
        declare(*stmt.children[0], loop_scope);
        block(*stmt.children.back(), loop_scope, false);
        return;
      }
      case NodeKind::generic_for: {
        for (std::size_t i = stmt.arity; i + 1 < stmt.children.size(); ++i) expression(*stmt.children[i], scope);
        const auto loop_scope = child_scope(scope);
        for (std::size_t i = 0; i < stmt.arity; ++i) declare(*stmt.children[i], loop_scope);
        if (!stmt.children.empty()) block(*stmt.children.back(), loop_scope, false);
        return;
      }
      case NodeKind::block: block(stmt, scope, true); return;
      default: return;
    }
  }
};
}  // namespace

Resolution resolve(Node& chunk) { return Resolver().run(chunk); }
}  // namespace prometheus
