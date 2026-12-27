#include "visibility.hpp"

#include "scope.hpp"

namespace prometheus {
namespace js {
namespace {

enum class Place { After, From, Inside };

bool declared_place(const Binding* binding, Place& place) {
  const JN* declaration = binding->declaration;
  if (!declaration) return false;
  if (declaration->kind == JK::LocalDeclaration) place = Place::After;
  else if (declaration->kind == JK::LocalFunction) place = Place::From;
  else place = Place::Inside;
  return true;
}

}  // namespace

bool sees_declaration(const Positions& positions, const Binding* binding, const JN* read) {
  Place place{};
  if (!declared_place(binding, place)) return false;
  const Frame* e = positions.path(binding->declaration);
  const Frame* f = positions.path(read);
  if (!e || !f || f->depth < e->depth) return false;
  const Frame* g = f;
  while (g->depth > e->depth && g->up) g = g->up;
  if (g->up != e->up || g->block != e->block) return false;
  if (place == Place::After) return g->at > e->at;
  if (place == Place::From) return g->at >= e->at;
  return g->at == e->at && f->depth > e->depth;
}

}  // namespace js
}  // namespace prometheus
