#include "../core/parser.hpp"

#include <cassert>
#include <string>

int main() {
  const std::u16string source = u"local total = 0\nfor i = 1, 4 do\n  total = total + i\nend\nif total > 0 then\n  print(({value = total}).value)\nelse\n  return nil\nend";
  auto parsed = prometheus::parse(source);
  assert(parsed.root && parsed.root->kind == prometheus::NodeKind::chunk);
  const auto& statements = parsed.root->children.front()->children;
  assert(statements.size() == 3);
  assert(statements[0]->kind == prometheus::NodeKind::local_decl);
  assert(statements[1]->kind == prometheus::NodeKind::numeric_for);
  assert(statements[2]->kind == prometheus::NodeKind::if_stmt);
  assert(statements[1]->children.back()->children.front()->kind == prometheus::NodeKind::assignment);

  auto expressions = prometheus::parse(u"local x: number, y: {a: string} = 1, 2\nreturn -2^2, not 1 == 2");
  const auto& values = expressions.root->children.front()->children;
  assert(values.front()->kind == prometheus::NodeKind::local_decl);
  const auto& returned = values.back()->children;
  assert(returned.size() == 2);
  assert(returned[0]->kind == prometheus::NodeKind::unary);
  assert(returned[0]->children.front()->kind == prometheus::NodeKind::binary);
  // `not` binds tighter than comparison operators: `not 1==2` is `(not 1) == 2`.
  assert(returned[1]->kind == prometheus::NodeKind::binary);
  assert(returned[1]->children.front()->kind == prometheus::NodeKind::unary);

  auto luau = prometheus::parse(u"type Id = string | number\nexport type Box<T> = { value: T }\nlocal x: Box<string> = if ok then value :: string else \"fallback\"\nreturn x");
  const auto& luau_statements = luau.root->children.front()->children;
  assert(luau_statements.size() == 4);
  assert(luau_statements[0]->kind == prometheus::NodeKind::type_decl);
  assert(luau_statements[1]->kind == prometheus::NodeKind::type_decl);
  assert(luau_statements[2]->kind == prometheus::NodeKind::local_decl);
  assert(luau_statements[2]->children[1]->kind == prometheus::NodeKind::if_expr);
  assert(luau_statements[3]->kind == prometheus::NodeKind::return_stmt);

  bool located = false;
  try { (void)prometheus::parse(u"local a = 1\nreturn (a + )"); }
  catch (const prometheus::ParseError& error) { located = error.line == 2 && error.column == 13; }
  assert(located);
}
