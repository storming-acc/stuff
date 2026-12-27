#include "printer.hpp"

#include <sstream>

namespace prometheus {
namespace {
class Printer {
 public:
  explicit Printer(std::u16string_view source) : source_(source) {}
  std::u16string run(const Node& root) {
    const Node* body = &root;
    if (root.kind == NodeKind::chunk && !root.children.empty()) body = root.children.front().get();
    if (body->kind == NodeKind::block) block(*body, 0);
    else statement(*body, 0);
    return std::move(out_);
  }
 private:
  std::u16string_view source_;
  std::u16string out_;
  static std::u16string indent(unsigned depth) { return std::u16string(depth * 2, u' '); }
  void append(std::u16string_view value) { out_.append(value); }
  void block(const Node& node, unsigned depth) {
    for (const auto& child : node.children) statement(*child, depth);
  }
  void expression(const Node& node) {
    switch (node.kind) {
      case NodeKind::name: case NodeKind::number: case NodeKind::string_literal:
      case NodeKind::nil_literal: case NodeKind::bool_literal: case NodeKind::vararg:
        append(node.text); return;
      case NodeKind::paren:
        append(u"("); expression(*node.children[0]); append(u")"); return;
      case NodeKind::unary:
        append(node.text); if (node.text == u"not") append(u" "); expression(*node.children[0]); return;
      case NodeKind::binary:
        if (node.text == u"if") {
          append(u"if ");
          for (std::size_t i = 0; i + 1 < node.children.size(); i += 2) {
            if (i) append(u" elseif ");
            expression(*node.children[i]); append(u" then "); expression(*node.children[i + 1]);
          }
          if (node.children.size() % 2) { append(u" else "); expression(*node.children.back()); }
          return;
        }
        append(u"("); expression(*node.children[0]); append(u" "); append(node.text); append(u" "); expression(*node.children[1]); append(u")"); return;
      case NodeKind::if_expr:
        append(u"if ");
        for (std::size_t i = 0; i + 1 < node.children.size(); i += 2) {
          if (i) append(u" elseif ");
          expression(*node.children[i]); append(u" then "); expression(*node.children[i + 1]);
        }
        if (node.children.size() % 2) { append(u" else "); expression(*node.children.back()); }
        return;
      case NodeKind::type_cast:
        append(u"("); expression(*node.children[0]); append(u" :: "); append(node.text); append(u")"); return;
      case NodeKind::member:
        postfix_base(*node.children[0]); append(u"."); expression(*node.children[1]); return;
      case NodeKind::index:
        postfix_base(*node.children[0]); append(u"["); expression(*node.children[1]); append(u"]"); return;
      case NodeKind::call:
        postfix_base(*node.children[0]); arguments(node, 1); return;
      case NodeKind::method_call:
        postfix_base(*node.children[0]); append(u":"); expression(*node.children[1]); arguments(node, 2); return;
      case NodeKind::table:
        append(u"{");
        for (std::size_t i = 0; i < node.children.size(); ++i) {
          if (i) append(u", ");
          const auto& field = *node.children[i];
          if (field.kind == NodeKind::array_field) expression(*field.children[0]);
          else if (field.kind == NodeKind::field) {
            if (field.text == u"named") { expression(*field.children[0]); append(u" = "); expression(*field.children[1]); }
            else { append(u"["); expression(*field.children[0]); append(u"] = "); expression(*field.children[1]); }
          }
        }
        append(u"}"); return;
      case NodeKind::function_expr:
        function_body(node, 0, true); return;
      default: append(u"nil"); return;
    }
  }
  void postfix_base(const Node& node) {
    const bool needs_parens = node.kind == NodeKind::number || node.kind == NodeKind::nil_literal ||
        node.kind == NodeKind::bool_literal || node.kind == NodeKind::binary || node.kind == NodeKind::unary ||
        node.kind == NodeKind::if_expr || node.kind == NodeKind::type_cast || node.kind == NodeKind::function_expr;
    if (needs_parens) append(u"(");
    expression(node);
    if (needs_parens) append(u")");
  }
  void arguments(const Node& node, std::size_t from) {
    append(u"(");
    for (std::size_t i = from; i < node.children.size(); ++i) {
      if (i != from) append(u", ");
      expression(*node.children[i]);
    }
    append(u")");
  }
  void parameters(const Node& fn) {
    append(u"(");
    for (std::size_t i = 0; i < fn.arity; ++i) {
      if (i) append(u", ");
      expression(*fn.children[i]);
    }
    append(u")");
  }
  void function_body(const Node& fn, unsigned depth, bool keyword) {
    if (keyword) append(u"function");
    parameters(fn);
    append(u"\n");
    if (!fn.children.empty() && fn.children.back()->kind == NodeKind::block) block(*fn.children.back(), depth + 1);
    append(indent(depth)); append(u"end");
  }
  void statement(const Node& node, unsigned depth) {
    append(indent(depth));
    switch (node.kind) {
      case NodeKind::type_decl:
        if (node.end >= node.begin && node.end <= source_.size()) append(source_.substr(node.begin, node.end - node.begin));
        break;
      case NodeKind::local_decl:
        append(u"local ");
        for (std::size_t i = 0; i < node.arity; ++i) { if (i) append(u", "); expression(*node.children[i]); }
        if (node.children.size() > node.arity) {
          append(u" = ");
          for (std::size_t i = node.arity; i < node.children.size(); ++i) { if (i > node.arity) append(u", "); expression(*node.children[i]); }
        }
        break;
      case NodeKind::local_function:
        append(u"local function "); expression(*node.children[0]); append(u"(");
        {
          const auto& fn = *node.children[1];
          for (std::size_t i = 0; i < fn.arity; ++i) { if (i) append(u", "); expression(*fn.children[i]); }
          append(u")\n");
          if (!fn.children.empty()) block(*fn.children.back(), depth + 1);
          append(indent(depth)); append(u"end");
        }
        break;
      case NodeKind::function_decl:
        append(u"function ");
        for (std::size_t i = 0; i + 1 < node.children.size(); ++i) {
          if (i) append(i - 1 < node.text.size() && node.text[i - 1] == u':' ? u":" : u".");
          expression(*node.children[i]);
        }
        append(u"(");
        {
          const auto& fn = *node.children.back();
          for (std::size_t i = 0; i < fn.arity; ++i) { if (i) append(u", "); expression(*fn.children[i]); }
          append(u")\n"); if (!fn.children.empty()) block(*fn.children.back(), depth + 1);
        }
        append(indent(depth)); append(u"end");
        break;
      case NodeKind::assignment:
        for (std::size_t i = 0; i < node.arity; ++i) { if (i) append(u", "); expression(*node.children[i]); }
        append(u" "); append(node.text.empty() ? std::u16string_view(u"=") : std::u16string_view(node.text)); append(u" ");
        for (std::size_t i = node.arity; i < node.children.size(); ++i) { if (i > node.arity) append(u", "); expression(*node.children[i]); }
        break;
      case NodeKind::call_stmt: expression(*node.children[0]); break;
      case NodeKind::return_stmt:
        append(u"return");
        for (std::size_t i = 0; i < node.children.size(); ++i) { append(i ? u", " : u" "); expression(*node.children[i]); }
        break;
      case NodeKind::break_stmt: append(u"break"); break;
      case NodeKind::continue_stmt: append(u"continue"); break;
      case NodeKind::do_stmt:
        append(u"do\n"); block(*node.children[0], depth + 1); append(indent(depth)); append(u"end"); break;
      case NodeKind::while_stmt:
        append(u"while "); expression(*node.children[0]); append(u" do\n"); block(*node.children[1], depth + 1); append(indent(depth)); append(u"end"); break;
      case NodeKind::repeat_stmt:
        append(u"repeat\n"); block(*node.children[0], depth + 1); append(indent(depth)); append(u"until "); expression(*node.children[1]); break;
      case NodeKind::if_stmt: {
        for (std::size_t branch = 0; branch < node.arity; ++branch) {
          if (branch == 0) append(u"if "); else { append(indent(depth)); append(u"elseif "); }
          expression(*node.children[2 * branch]); append(u" then\n"); block(*node.children[2 * branch + 1], depth + 1);
        }
        if (node.children.size() > node.arity * 2) { append(indent(depth)); append(u"else\n"); block(*node.children.back(), depth + 1); }
        append(indent(depth)); append(u"end"); break;
      }
      case NodeKind::numeric_for: {
        append(u"for "); expression(*node.children[0]); append(u" = ");
        const auto body = node.children.size() - 1;
        for (std::size_t i = 1; i < body; ++i) { if (i > 1) append(u", "); expression(*node.children[i]); }
        append(u" do\n"); block(*node.children.back(), depth + 1); append(indent(depth)); append(u"end"); break;
      }
      case NodeKind::generic_for: {
        append(u"for ");
        for (std::size_t i = 0; i < node.arity; ++i) { if (i) append(u", "); expression(*node.children[i]); }
        append(u" in ");
        for (std::size_t i = node.arity; i + 1 < node.children.size(); ++i) { if (i > node.arity) append(u", "); expression(*node.children[i]); }
        append(u" do\n"); block(*node.children.back(), depth + 1); append(indent(depth)); append(u"end"); break;
      }
      default: expression(node); break;
    }
    append(u"\n");
  }
};
}  // namespace

std::u16string print(const Node& root, std::u16string_view source) { return Printer(source).run(root); }
}  // namespace prometheus
