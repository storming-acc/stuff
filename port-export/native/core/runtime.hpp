#pragma once

// Port of src/flow.js runtime modules `o` (values: LuaTable, LuaFunction, the key and value rules)
// and `n` (the undo log: fresh stamps, touch, attempt/undo/commit, record, witness). Keys keep the
// JavaScript Map order (insertion order; re-inserting a deleted key appends it), and -0 keys are
// stored as 0. Nil keys are not valid Lua keys and are not supported here (set with nil deletes).
// NaN keys are not supported either.

#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <memory>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace prometheus {
namespace runtime {

struct Table;
struct Cell;
struct Function;
struct Object;

// A Lua value: nil (monostate), boolean, number, string, table, or function. Identity (not
// contents) is compared for tables and functions.
using Value = std::variant<std::monostate, bool, double, std::string, Table*, Function*>;

bool value_less(const Value& a, const Value& b);

struct ValueLess {
  bool operator()(const Value& a, const Value& b) const { return value_less(a, b); }
};

struct Object {
  long stamp = 0;  // src/flow.js `stamp`: when the object was created (see fresh())
  virtual ~Object() = default;
};

struct Function {
  std::string name;
  virtual ~Function() = default;
  // True for a Lua closure (flow.js LuaFunction), false for a builtin (a plain JS function in flow.js).
  virtual bool is_closure() const { return false; }
};

struct Table : Object {
  using Entries = std::list<std::pair<Value, Value>>;
  Entries entries;  // insertion order, the order of the JavaScript Map
  std::map<Value, Entries::iterator, ValueLess> index;
  Table* metatable = nullptr;

  Value get(const Value& key) const;
  void set(const Value& key, const Value& value);  // undo-logged; nil deletes
  void set_metatable(Table* metatable);             // undo-logged
  std::size_t length() const;                       // border: 1..n present
  std::vector<Value> keys() const;                  // insertion order
  std::vector<Value> values_1_to_length() const;    // src/flow.js rr()
};

struct Cell : Object {
  Value value;  // an interpreter variable cell (src/flow.js: an object with `value`, no `map`)
};

// src/flow.js n.fresh: a new stamp.
long fresh();
// The latest stamp (src/flow.js: the counter `c`, read when a frame begins).
long current_stamp();

// A table slot: a key, or the metatable (src/flow.js META), or none (a cell write).
struct SlotKey {
  bool meta = false;
  Value key;
  bool operator<(const SlotKey& other) const {
    if (meta != other.meta) return other.meta;
    return !meta && value_less(key, other.key);
  }
};

// src/flow.js n.touch: records a write of `object` at `slot` for every active frame.
// `slot` is std::nullopt for a cell write.
void touch(long stamp, Object* object, const std::optional<SlotKey>& slot);

// Frames of the undo log. A frame is an attempt (saved cells and table slots), a witness (the
// older objects written since the frame began), or a record (the objects written).
struct Frame {
  long since = 0;
  bool escaped = false;
  bool has_saved = false;
  bool has_slots = false;
  bool has_older = false;
  bool has_writes = false;
  std::map<Cell*, Value> saved;                                     // cell -> value before
  std::map<Table*, std::map<SlotKey, Value>> slots;                // table -> slot -> value before
  std::set<Object*> older;
  Object* last = nullptr;
  std::set<Object*> writes;
};

// src/flow.js n.undo: restore every saved cell and table slot of the frame.
void undo(Frame& frame);
// src/flow.js n.commit: restore saved cells only, then forget the frame's saves.
void commit(Frame& frame);

// src/flow.js n.attempt: runs `body` in an attempt frame. On a throw the frame is undone and the
// exception propagates. Returns the (popped) frame on success.
Frame attempt(const std::function<void()>& body);
// src/flow.js n.witness: the frame's escaped flag and older objects.
Frame witness(const std::function<void()>& body);
// src/flow.js n.record: the objects written inside `body`.
Frame record(const std::function<void()>& body);

// Explicit frame push and pop, for drivers that run nested blocks one statement at a time. The
// frame must outlive its push. Pop removes the most recent push.
void push_frame(Frame& frame);
void pop_frame();

// Frame stack depth (for tests).
std::size_t frame_depth();

}  // namespace runtime
}  // namespace prometheus
