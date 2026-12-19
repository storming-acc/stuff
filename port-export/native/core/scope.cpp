#include "scope.hpp"

#include <stdexcept>

namespace prometheus {
namespace js {

namespace {

enum class Mode { Read, Write };

class Resolver {
 public:
  explicit Resolver(Resolution& out) : out_(out) {}

  // src/flow.js block(a, b): a new scope under `parent`, then the statements.
  void block(JN& node, Scope* parent) {
    Scope* scope = new_scope(parent);
    for (auto& statement : node.list) statement_in(*statement, scope);
  }

  void function(JN& fn, Scope* parent) {  // src/flow.js te(a, b)
    level_ += 1;
    Scope* scope = new_scope(parent);
    fn.bindings.clear();
    for (const auto& param : fn.names) fn.bindings.push_back(declare(scope, param, Binding::Kind::Param, &fn, nullptr));
    for (auto& statement : fn.a->list) statement_in(*statement, scope);
    level_ -= 1;
  }

  void expression(JN* node, Scope* scope, Mode mode = Mode::Read) {
    if (!node) return;
    switch (node->kind) {
      case JK::Name: reference(scope, *node, mode); return;
      case JK::Index: expression(node->a.get(), scope); expression(node->b.get(), scope); return;
      case JK::Call: case JK::MethodCall:
        expression(node->a.get(), scope);
        for (auto& arg : node->list) expression(arg.get(), scope);
        return;
      case JK::Function: function(*node, scope); return;
      case JK::Table:
        for (auto& entry : node->list) {
          if (entry->a) expression(entry->a.get(), scope);
          expression(entry->b.get(), scope);
        }
        return;
      case JK::Binary: expression(node->a.get(), scope); expression(node->b.get(), scope); return;
      case JK::Unary: case JK::Paren: expression(node->a.get(), scope); return;
      default: return;
    }
  }

 private:
  Resolution& out_;
  int level_ = 0;

  Scope* new_scope(Scope* parent) {
    out_.scopes.push_back(std::make_unique<Scope>());
    Scope* scope = out_.scopes.back().get();
    scope->parent = parent;
    scope->level = level_;
    return scope;
  }

  Binding* declare(Scope* scope, const S& name, Binding::Kind kind, JN* declaration, JN* initializer) {
    auto binding = std::make_unique<Binding>();
    binding->id = static_cast<int>(out_.bindings.size()) + 1;
    binding->name = name;
    binding->kind = kind;
    binding->level = scope->level;
    binding->declaration = declaration;
    binding->initializer = initializer;
    Binding* raw = binding.get();
    out_.bindings.push_back(std::move(binding));
    scope->bindings[name] = raw;
    return raw;
  }

  Binding* global(const S& name) {
    auto found = out_.globals.find(name);
    if (found != out_.globals.end()) return found->second;
    auto binding = std::make_unique<Binding>();
    binding->id = static_cast<int>(out_.bindings.size()) + 1;
    binding->name = name;
    binding->kind = Binding::Kind::Global;
    binding->level = 0;
    Binding* raw = binding.get();
    out_.bindings.push_back(std::move(binding));
    out_.globals[name] = raw;
    return raw;
  }

  void reference(Scope* scope, JN& name, Mode mode) {
    Binding* binding = scope->lookup(name.str);
    if (!binding) binding = global(name.str);
    name.binding = binding;
    if (binding->kind != Binding::Kind::Global && binding->level < level_) binding->captured = true;
    if (mode == Mode::Write) binding->writes.push_back(&name);
    else binding->reads.push_back(&name);
  }

  void statement_in(JN& node, Scope* scope) {
    switch (node.kind) {
      case JK::LocalDeclaration:
        for (auto& value : node.list) expression(value.get(), scope);
        node.bindings.clear();
        for (const auto& name : node.names) node.bindings.push_back(declare(scope, name, Binding::Kind::Local, &node, &node));
        return;
      case JK::LocalFunction:
        node.binding = declare(scope, node.str, Binding::Kind::Local, &node, &node);
        function(*node.a, scope);
        return;
      case JK::FunctionDeclaration:
        expression(node.a.get(), scope, Mode::Write);
        function(*node.b, scope);
        return;
      case JK::Assignment:
        for (auto& value : node.list2) expression(value.get(), scope);
        for (auto& target : node.list) expression(target.get(), scope, Mode::Write);
        return;
      case JK::CallStatement: expression(node.a.get(), scope); return;
      case JK::Return: for (auto& value : node.list) expression(value.get(), scope); return;
      case JK::Break: case JK::Continue: return;
      case JK::Do: block(*node.a, scope); return;
      case JK::While: expression(node.a.get(), scope); block(*node.b, scope); return;
      case JK::Repeat: {
        Scope* inner = new_scope(scope);
        for (auto& statement : node.a->list) statement_in(*statement, inner);
        expression(node.b.get(), inner);
        return;
      }
      case JK::If:
        expression(node.a.get(), scope);
        block(*node.b, scope);
        for (auto& clause : node.elifs) {
          expression(clause.first.get(), scope);
          block(*clause.second, scope);
        }
        if (node.els) block(*node.els, scope);
        return;
      case JK::NumericFor: {
        expression(node.a.get(), scope);
        expression(node.b.get(), scope);
        if (node.c) expression(node.c.get(), scope);
        Scope* inner = new_scope(scope);
        node.binding = declare(inner, node.str, Binding::Kind::Local, &node, nullptr);
        for (auto& statement : node.d->list) statement_in(*statement, inner);
        return;
      }
      case JK::GenericFor: {
        for (auto& value : node.list) expression(value.get(), scope);
        Scope* inner = new_scope(scope);
        node.bindings.clear();
        for (const auto& name : node.names) node.bindings.push_back(declare(inner, name, Binding::Kind::Local, &node, nullptr));
        for (auto& statement : node.a->list) statement_in(*statement, inner);
        return;
      }
      case JK::Goto: case JK::Label:
        // Jump statements carry no expressions or bindings; flow.js resolves them the same way.
        return;
      default:
        throw std::runtime_error("unsupported statement for the resolver");
    }
  }
};

}  // namespace

Resolution resolve(JN& body) {
  Resolution out;
  Resolver resolver(out);
  // src/flow.js resolve(): a root scope, then block(body, root).
  out.scopes.push_back(std::make_unique<Scope>());
  Scope* root = out.scopes.back().get();
  resolver.block(body, root);
  return out;
}

bool is_global_name(const JN* node) {
  return node && node->kind == JK::Name && (!node->binding || node->binding->kind == Binding::Kind::Global);
}

void detach_bindings(JN& body) {
  body.binding = nullptr;
  body.bindings.clear();
  for_each_child(body, [](NP& child) { detach_bindings(*child); });
}

}  // namespace js
}  // namespace prometheus
