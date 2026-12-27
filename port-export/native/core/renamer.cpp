#include "renamer.hpp"

#include "resolver.hpp"

#include <algorithm>
#include <cctype>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace prometheus {
namespace {
bool generated(std::u16string_view name) {
  std::size_t at = name.size() >= 2 && name.substr(0, 2) == u"v_" ? 2 :
      !name.empty() && name[0] == u'v' ? 1 : name.size() >= 3 && name.substr(0, 3) == u"arg" ? 3 : 0;
  if (!at || at == name.size()) return false;
  for (; at < name.size(); ++at) if (name[at] < u'0' || name[at] > u'9') return false;
  return true;
}
std::u16string lower_first(std::u16string value) {
  if (!value.empty() && value.front() >= u'A' && value.front() <= u'Z') value.front() += u'a' - u'A';
  return value;
}
std::u16string from_ascii(std::string_view value) {
  return std::u16string(value.begin(), value.end());
}
std::u16string string_contents(const Node& node) {
  if (node.kind != NodeKind::string_literal || node.text.size() < 2) return {};
  const auto quote = node.text.front();
  if (quote == u'[' || quote == u'`') return {};
  return node.text.substr(1, node.text.size() - 2);
}
std::u16string title_to_name(std::u16string value) {
  if (value.empty()) return {};
  for (auto& ch : value) {
    if (!((ch >= u'a' && ch <= u'z') || (ch >= u'A' && ch <= u'Z') || (ch >= u'0' && ch <= u'9') || ch == u'_')) ch = u'_';
  }
  if (value.front() >= u'0' && value.front() <= u'9') value.insert(value.begin(), u'_');
  return lower_first(std::move(value));
}
std::u16string class_hint(const std::u16string& class_name) {
  static const std::unordered_map<std::u16string, std::u16string> names = {
    {u"Part",u"part"},{u"Folder",u"folder"},{u"Model",u"model"},{u"Tool",u"tool"},
    {u"ScreenGui",u"screenGui"},{u"Frame",u"frame"},{u"TextLabel",u"textLabel"},
    {u"TextButton",u"textButton"},{u"LocalScript",u"localScript"},{u"Script",u"script"},
    {u"ModuleScript",u"moduleScript"},{u"RemoteEvent",u"remoteEvent"},{u"RemoteFunction",u"remoteFunction"},
    {u"Humanoid",u"humanoid"},{u"Animation",u"animation"},{u"Sound",u"sound"}
  };
  auto it = names.find(class_name);
  return it == names.end() ? lower_first(class_name) : it->second;
}
std::u16string infer(const Node& expression) {
  switch (expression.kind) {
    case NodeKind::table: return u"tbl";
    case NodeKind::function_expr: return u"func";
    case NodeKind::member: {
      if (expression.children.size() < 2) return {};
      const auto& property = expression.children[1]->text;
      static const std::unordered_map<std::u16string, std::u16string> known = {
        {u"LocalPlayer",u"localPlayer"},{u"Character",u"character"},{u"UserId",u"userId"},
        {u"Name",u"name"},{u"Health",u"health"},{u"Humanoid",u"humanoid"},
        {u"Position",u"position"},{u"Parent",u"parent"},{u"Value",u"value"}
      };
      auto it = known.find(property);
      return it == known.end() ? lower_first(property) : it->second;
    }
    case NodeKind::method_call: {
      if (expression.children.size() < 2) return {};
      const auto& method = expression.children[1]->text;
      if (method == u"GetService" && expression.children[0]->kind == NodeKind::name &&
          expression.children[0]->text == u"game" && expression.children.size() > 2) {
        const auto service = string_contents(*expression.children[2]);
        static const std::unordered_map<std::u16string, std::u16string> services = {
          {u"Players",u"players"},{u"Workspace",u"workspace"},{u"ReplicatedStorage",u"replicatedStorage"},
          {u"RunService",u"runService"},{u"UserInputService",u"userInputService"},
          {u"TweenService",u"tweenService"},{u"HttpService",u"httpService"},
          {u"MarketplaceService",u"marketplaceService"},{u"Lighting",u"lighting"},
          {u"Debris",u"debris"},{u"StarterGui",u"starterGui"}
        };
        auto it = services.find(service);
        return it == services.end() ? lower_first(service) : it->second;
      }
      if (method == u"GetPlayers") return u"playerList";
      if (method == u"GetChildren") return u"children";
      if (method == u"GetDescendants") return u"descendants";
      if (method == u"FindFirstChild" || method == u"WaitForChild") {
        if (expression.children.size() > 2) {
          auto hint = title_to_name(string_contents(*expression.children[2]));
          if (!hint.empty()) return hint;
        }
      }
      return lower_first(method);
    }
    case NodeKind::call: {
      if (expression.children.empty()) return {};
      const auto& callee = *expression.children[0];
      if (callee.kind == NodeKind::member && callee.children.size() == 2 &&
          callee.children[0]->kind == NodeKind::name && callee.children[0]->text == u"game" && callee.children[1]->text == u"GetService" && expression.children.size() > 1) {
        const auto service = string_contents(*expression.children[1]);
        static const std::unordered_map<std::u16string, std::u16string> services = {
          {u"Players",u"players"},{u"Workspace",u"workspace"},{u"ReplicatedStorage",u"replicatedStorage"},
          {u"RunService",u"runService"},{u"UserInputService",u"userInputService"},
          {u"TweenService",u"tweenService"},{u"HttpService",u"httpService"},
          {u"MarketplaceService",u"marketplaceService"},{u"Lighting",u"lighting"},
          {u"Debris",u"debris"},{u"StarterGui",u"starterGui"}
        };
        auto it = services.find(service);
        return it == services.end() ? lower_first(service) : it->second;
      }
      if (callee.kind == NodeKind::member && callee.children.size() == 2 &&
          callee.children[0]->kind == NodeKind::name && callee.children[0]->text == u"Instance" &&
          callee.children[1]->text == u"new" && expression.children.size() > 1)
        return class_hint(string_contents(*expression.children[1]));
      if (callee.kind == NodeKind::name && callee.text == u"require" && expression.children.size() > 1)
        return title_to_name(string_contents(*expression.children[1]));
      return infer(callee);
    }
    case NodeKind::paren: case NodeKind::type_cast:
      return expression.children.empty() ? std::u16string{} : infer(*expression.children[0]);
    default: return {};
  }
}
void set_candidate(std::vector<std::u16string>& candidates, const Node& name, std::u16string hint) {
  if (name.binding_id < candidates.size() && candidates[name.binding_id].empty() && !hint.empty())
    candidates[name.binding_id] = std::move(hint);
}
void gather_hints(const Node& node, std::vector<std::u16string>& candidates) {
  if (node.kind == NodeKind::local_decl) {
    if (node.children.size() == node.arity * 2) {
      for (std::size_t i = 0; i < node.arity; ++i)
        set_candidate(candidates, *node.children[i], infer(*node.children[node.arity + i]));
    }
  } else if (node.kind == NodeKind::assignment && node.children.size() == node.arity * 2) {
    for (std::size_t i = 0; i < node.arity; ++i) {
      if (node.children[i]->kind == NodeKind::name)
        set_candidate(candidates, *node.children[i], infer(*node.children[node.arity + i]));
    }
  } else if (node.kind == NodeKind::numeric_for && !node.children.empty()) {
    set_candidate(candidates, *node.children[0], u"index");
  } else if (node.kind == NodeKind::generic_for) {
    if (node.arity > 0) set_candidate(candidates, *node.children[0], u"index");
    std::u16string item = u"value";
    for (std::size_t i = node.arity; i + 1 < node.children.size(); ++i) {
      const Node* iterator = node.children[i].get();
      if (iterator->kind == NodeKind::call && iterator->children.size() > 1 &&
          iterator->children[0]->kind == NodeKind::name &&
          (iterator->children[0]->text == u"ipairs" || iterator->children[0]->text == u"pairs"))
        iterator = iterator->children[1].get();
      const auto hint = infer(*iterator);
      if (hint == u"playerList") item = u"player";
    }
    if (node.arity > 1) set_candidate(candidates, *node.children[1], item);
  } else if (node.kind == NodeKind::local_function && !node.children.empty()) {
    set_candidate(candidates, *node.children[0], u"func");
  }
  if (node.kind == NodeKind::method_call && node.children.size() >= 3 && node.children[1]->text == u"Connect") {
    const auto& event = *node.children[0];
    std::u16string event_name;
    if (event.kind == NodeKind::member && event.children.size() > 1) event_name = event.children[1]->text;
    std::u16string parameter;
    if (event_name.find(u"Player") != std::u16string::npos || event_name == u"CharacterAdded") parameter = u"player";
    else if (event_name == u"Touched") parameter = u"part";
    else if (event_name.find(u"Input") != std::u16string::npos) parameter = u"input";
    else if (event_name == u"Heartbeat" || event_name == u"Stepped") parameter = u"deltaTime";
    if (!parameter.empty()) {
      for (std::size_t i = 2; i < node.children.size(); ++i) {
        const auto& fn = *node.children[i];
        if (fn.kind == NodeKind::function_expr && fn.arity && fn.children[0]->kind == NodeKind::name)
          set_candidate(candidates, *fn.children[0], parameter);
      }
    }
  }
  for (const auto& child : node.children) gather_hints(*child, candidates);
}
std::u16string unique_name(std::u16string base, const std::unordered_set<std::u16string>& used) {
  if (!used.count(base)) return base;
  for (std::size_t suffix = 2;; ++suffix) {
    auto candidate = base + from_ascii(std::to_string(suffix));
    if (!used.count(candidate)) return candidate;
  }
}
}  // namespace

RenameResult rename_generated(std::u16string_view source, Node& ast) {
  auto resolution = resolve(ast);
  std::vector<std::u16string> candidates(resolution.bindings.size());
  gather_hints(ast, candidates);
  std::vector<std::unordered_set<std::u16string>> occupied(resolution.scopes.size());
  for (const auto& binding : resolution.bindings)
    if (!generated(binding.name)) occupied[binding.scope].insert(binding.name);
  std::vector<std::u16string> chosen(candidates.size());
  for (const auto& binding : resolution.bindings) {
    if (!generated(binding.name)) continue;
    auto hint = candidates[binding.id];
    if (hint.empty()) hint = u"value";
    auto replacement = unique_name(std::move(hint), occupied[binding.scope]);
    occupied[binding.scope].insert(replacement);
    chosen[binding.id] = std::move(replacement);
  }
  struct Edit { std::size_t begin, end; std::u16string value; };
  std::vector<Edit> edits;
  for (const auto& binding : resolution.bindings) {
    if (chosen[binding.id].empty()) continue;
    std::unordered_set<Node*> occurrences{binding.declaration};
    occurrences.insert(binding.reads.begin(), binding.reads.end());
    occurrences.insert(binding.writes.begin(), binding.writes.end());
    for (const auto* node : occurrences)
      if (node && node->end >= node->begin && node->end <= source.size()) edits.push_back({node->begin, node->end, chosen[binding.id]});
  }
  std::sort(edits.begin(), edits.end(), [](const auto& a, const auto& b) { return a.begin > b.begin; });
  std::u16string output(source);
  std::size_t renamed = 0;
  for (const auto& edit : edits) output.replace(edit.begin, edit.end - edit.begin, edit.value);
  for (const auto& name : chosen) if (!name.empty()) ++renamed;
  return {std::move(output), renamed};
}
}  // namespace prometheus
