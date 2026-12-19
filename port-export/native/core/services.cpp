#include "services.hpp"

#include "predicates.hpp"
#include "scope.hpp"

#include <functional>
#include <string>
#include <iterator>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace prometheus {
namespace js {
namespace {

const S kGetService = u"GetService";

// src/flow.js ar.n(): the service name of `base:GetService("Name")` with a global base.
std::optional<S> service_name(const JN* node) {
  if (!node || node->kind != JK::MethodCall || node->str != kGetService) return std::nullopt;
  if (node->list.size() != 1) return std::nullopt;
  const JN* argument = bare(node->list[0].get());
  if (!argument || argument->kind != JK::String) return std::nullopt;
  const JN* base = bare(node->a.get());
  if (!base || base->kind != JK::Name) return std::nullopt;
  if (base->binding && base->binding->kind != Binding::Kind::Global) return std::nullopt;  // a local
  return argument->str;
}

struct ServiceDecl {
  S service;
  S name;
  const JN* initializer;  // the bare call that initialises `name`
};

// src/flow.js ar.p(): `local name = base:GetService("X")` with one name and one value.
std::optional<ServiceDecl> service_decl(const JN* statement) {
  if (!statement || statement->kind != JK::LocalDeclaration) return std::nullopt;
  if (statement->names.size() != 1 || statement->list.size() != 1) return std::nullopt;
  const JN* value = bare(statement->list[0].get());
  const auto service = service_name(value);
  if (!service) return std::nullopt;
  return ServiceDecl{*service, statement->names[0], value};
}

// src/flow.js ar.q(): how many leading statements are service declarations.
std::size_t leading_decls(const std::vector<NP>& statements) {
  std::size_t count = 0;
  while (count < statements.size() && service_decl(statements[count].get())) count += 1;
  return count;
}

std::vector<JN*> preorder(JN& root) {
  std::vector<JN*> out;
  std::vector<JN*> stack{&root};
  // Pre-order with children in source order: push in reverse onto the stack.
  while (!stack.empty()) {
    JN* node = stack.back();
    stack.pop_back();
    out.push_back(node);
    std::vector<JN*> children;
    for_each_child(*node, [&](NP& child) { children.push_back(child.get()); });
    for (auto it = children.rbegin(); it != children.rend(); ++it) stack.push_back(*it);
  }
  return out;
}

}  // namespace

bool is_service_call(const JN* node) { return service_name(node).has_value(); }

std::size_t gather_services(JN& chunk) {
  // Every service call in pre-order, grouped by service in first-seen order (src/flow.js `i`).
  std::vector<JN*> calls;
  std::map<S, std::vector<JN*>> by_service;
  std::vector<S> order;
  for (JN* node : preorder(chunk)) {
    const auto service = service_name(node);
    if (!service) continue;
    calls.push_back(node);
    if (!by_service.count(*service)) order.push_back(*service);
    by_service[*service].push_back(node);
  }
  if (calls.empty()) return 0;

  const std::size_t leading = leading_decls(chunk.list);
  // The first leading declaration of each service (src/flow.js `l`).
  std::map<S, ServiceDecl> declared;
  for (std::size_t i = 0; i < leading; ++i) {
    const auto decl = service_decl(chunk.list[i].get());
    if (!declared.count(decl->service)) declared.emplace(decl->service, *decl);
  }
  // Nothing to do when every service already has one leading declaration that is its only call.
  bool covered = true;
  for (const S& service : order) {
    const auto found = declared.find(service);
    covered = covered && found != declared.end() && by_service[service].size() == 1
      && by_service[service][0] == found->second.initializer;
  }
  if (covered) return 0;

  std::set<S> used = chunk_names(chunk);
  auto fresh = [&]() {
    for (int n = 1;; ++n) {
      const std::string digits = std::to_string(n);
      S name = u"service" + S(digits.begin(), digits.end());  // ASCII digits
      if (!used.count(name)) {
        used.insert(name);
        return name;
      }
    }
  };

  std::vector<NP> inserted;                              // src/flow.js `u`
  std::map<const JN*, NP> replacements;                  // call -> name that replaces it (`v`)
  for (const S& service : order) {
    auto found = declared.find(service);
    if (found == declared.end()) {
      // The first call's base names the global the service is read from.
      const JN* base = bare(by_service[service][0]->a.get());
      const S name = fresh();
      auto base_name = std::make_unique<JN>(JK::Name);
      base_name->str = base->str;
      auto argument = std::make_unique<JN>(JK::String);
      argument->str = service;
      auto call = std::make_unique<JN>(JK::MethodCall);
      call->a = std::move(base_name);
      call->str = kGetService;
      call->list.push_back(std::move(argument));
      auto declaration = std::make_unique<JN>(JK::LocalDeclaration);
      declaration->names.push_back(name);
      declaration->list.push_back(std::move(call));
      inserted.push_back(std::move(declaration));
      found = declared.emplace(service, ServiceDecl{service, name, nullptr}).first;
    }
    for (JN* call : by_service[service]) {
      if (call == found->second.initializer) continue;
      auto name = std::make_unique<JN>(JK::Name);
      name->str = found->second.name;
      replacements.emplace(call, std::move(name));
    }
  }

  // Calls that are whole statements are removed instead of replaced (src/flow.js `w`).
  std::set<const JN*> removed;
  auto remove_statements = [&](JN& block) {
    for (auto& statement : block.list) {
      if (statement->kind != JK::CallStatement || !statement->a) continue;
      const JN* call = bare(statement->a.get());
      const auto found = replacements.find(call);
      if (found == replacements.end()) continue;
      replacements.erase(found);
      removed.insert(statement.get());
    }
  };
  std::function<void(JN&)> visit_blocks = [&](JN& node) {
    if (node.kind == JK::Block) remove_statements(node);
    for_each_child(node, [&](NP& child) { visit_blocks(*child); });
  };
  visit_blocks(chunk);

  const std::size_t changed = replacements.size() + inserted.size() + removed.size();
  if (!changed) return 0;

  // Replace the remaining calls by their names (post-order, like the reference transform).
  auto replace = [&](NP& slot) {
    if (!slot) return;
    const auto found = replacements.find(slot.get());
    if (found != replacements.end()) slot = std::move(found->second);
  };
  for_each_child(chunk, [&](NP& child) { transform(child, replace); });

  // Drop the statements that were only a service call, then insert the new declarations after
  // the leading declarations.
  std::function<void(JN&)> drop = [&](JN& node) {
    if (node.kind == JK::Block) {
      std::vector<NP> kept;
      for (auto& statement : node.list) {
        if (!removed.count(statement.get())) kept.push_back(std::move(statement));
      }
      node.list = std::move(kept);
    }
    for_each_child(node, [&](NP& child) { drop(*child); });
  };
  if (!removed.empty()) drop(chunk);

  const std::size_t position = leading_decls(chunk.list);
  chunk.list.insert(chunk.list.begin() + static_cast<std::ptrdiff_t>(position),
                    std::make_move_iterator(inserted.begin()), std::make_move_iterator(inserted.end()));
  return changed;
}

}  // namespace js
}  // namespace prometheus
