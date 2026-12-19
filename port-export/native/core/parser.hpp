#pragma once

#include "lexer.hpp"

#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace prometheus {

enum class NodeKind {
  chunk, block, local_decl, local_function, function_decl, function_expr,
  assignment, type_decl, call_stmt, return_stmt, break_stmt, continue_stmt, do_stmt,
  while_stmt, repeat_stmt, if_stmt, numeric_for, generic_for,
  name, number, string_literal, nil_literal, bool_literal, vararg,
  unary, binary, if_expr, type_cast, paren, index, member, call, method_call, table, field, array_field
};

struct Node {
  NodeKind kind;
  std::size_t begin = 0;
  std::size_t end = 0;
  std::u16string text;
  // Number of leading binding/target/parameter children for declaration nodes.
  std::size_t arity = 0;
  std::size_t binding_id = static_cast<std::size_t>(-1);
  std::size_t scope_id = static_cast<std::size_t>(-1);
  std::vector<std::unique_ptr<Node>> children;
};

class ParseError : public std::runtime_error {
 public:
  ParseError(std::string message, std::size_t offset, unsigned line, unsigned column);
  std::size_t offset;
  unsigned line;
  unsigned column;
};

struct ParseResult {
  std::unique_ptr<Node> root;
  std::vector<Token> tokens;
};

ParseResult parse(std::u16string_view source);

}  // namespace prometheus
