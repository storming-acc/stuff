#include "runtime.hpp"

#include <stdexcept>

namespace prometheus {
namespace runtime {
namespace {

long g_counter = 0;
std::vector<Frame*> g_frames;

// Rank of the variant alternative, so that values of different kinds never compare equal.
std::size_t rank(const Value& v) { return v.index(); }

}  // namespace

bool value_less(const Value& a, const Value& b) {
  if (rank(a) != rank(b)) return rank(a) < rank(b);
  switch (a.index()) {
    case 0: return false;
    case 1: return std::get<bool>(a) < std::get<bool>(b);
    case 2: return std::get<double>(a) < std::get<double>(b);
    case 3: return std::get<std::string>(a) < std::get<std::string>(b);
    case 4: return std::get<Table*>(a) < std::get<Table*>(b);
    default: return std::get<Function*>(a) < std::get<Function*>(b);
  }
}

// Normalizes a key: -0 becomes 0 (src/flow.js LuaTable.set).
static Value normalize_key(const Value& key) {
  if (const double* number = std::get_if<double>(&key)) {
    if (*number == 0) return Value(0.0);
  }
  return key;
}

long current_stamp() { return g_counter; }

long fresh() {
  g_counter += 1;
  return g_counter;
}

void touch(long stamp, Object* object, const std::optional<SlotKey>& slot) {
  for (Frame* frame : g_frames) {
    if (frame->has_writes) frame->writes.insert(object);
    if (stamp <= frame->since) {
      frame->escaped = true;
      if (frame->has_older && frame->last != object) {
        frame->last = object;
        frame->older.insert(object);
      }
    }
    Table* table = dynamic_cast<Table*>(object);
    Cell* cell = dynamic_cast<Cell*>(object);
    if (frame->has_slots && slot && table) {
      auto& saved_slots = frame->slots[table];
      if (!saved_slots.count(*slot)) {
        Value before;
        if (slot->meta) {
          before = table->metatable ? Value(table->metatable) : Value();
        } else {
          const auto found = table->index.find(slot->key);
          before = found == table->index.end() ? Value() : found->second->second;
        }
        saved_slots[*slot] = before;
      }
    }
    // Only cells need a saved value (tables are restored by slot).
    if (frame->has_saved && cell && !frame->saved.count(cell)) {
      frame->saved[cell] = cell->value;
    }
  }
}

Value Table::get(const Value& key) const {
  const auto found = index.find(normalize_key(key));
  return found == index.end() ? Value() : found->second->second;
}

void Table::set(const Value& key, const Value& value) {
  const Value k = normalize_key(key);
  SlotKey slot;
  slot.key = k;
  touch(stamp, this, slot);
  const auto found = index.find(k);
  if (std::holds_alternative<std::monostate>(value)) {
    if (found != index.end()) {
      entries.erase(found->second);
      index.erase(found);
    }
    return;
  }
  if (found != index.end()) {
    found->second->second = value;
    return;
  }
  entries.emplace_back(k, value);
  index.emplace(k, std::prev(entries.end()));
}

void Table::set_metatable(Table* mt) {
  SlotKey slot;
  slot.meta = true;
  touch(stamp, this, slot);
  metatable = mt;
}

std::size_t Table::length() const {
  std::size_t n = 0;
  while (!std::holds_alternative<std::monostate>(get(Value(static_cast<double>(n + 1))))) n += 1;
  return n;
}

std::vector<Value> Table::keys() const {
  std::vector<Value> out;
  out.reserve(entries.size());
  for (const auto& entry : entries) out.push_back(entry.first);
  return out;
}

std::vector<Value> Table::values_1_to_length() const {
  std::vector<Value> out;
  const std::size_t n = length();
  for (std::size_t i = 1; i <= n; i += 1) out.push_back(get(Value(static_cast<double>(i))));
  return out;
}

void undo(Frame& frame) {
  for (auto& [cell, before] : frame.saved) cell->value = before;
  for (auto& [table, slots] : frame.slots) {
    for (auto& [slot, before] : slots) {
      if (slot.meta) {
        table->metatable = std::holds_alternative<Table*>(before) ? std::get<Table*>(before) : nullptr;
      } else if (std::holds_alternative<std::monostate>(before)) {
        const auto found = table->index.find(slot.key);
        if (found != table->index.end()) {
          table->entries.erase(found->second);
          table->index.erase(found);
        }
      } else {
        const auto found = table->index.find(slot.key);
        if (found != table->index.end()) {
          found->second->second = before;
        } else {
          table->entries.emplace_back(slot.key, before);
          table->index.emplace(slot.key, std::prev(table->entries.end()));
        }
      }
    }
  }
  frame.saved.clear();
  frame.slots.clear();
}

void commit(Frame& frame) {
  for (auto& [cell, before] : frame.saved) cell->value = before;
  frame.saved.clear();
  frame.slots.clear();
}

void push_frame(Frame& frame) { g_frames.push_back(&frame); }

void pop_frame() {
  if (g_frames.empty()) throw std::logic_error("pop_frame on an empty undo log");
  g_frames.pop_back();
}

Frame attempt(const std::function<void()>& body) {
  Frame frame;
  frame.since = current_stamp();
  frame.has_saved = true;
  frame.has_slots = true;
  push_frame(frame);
  try {
    body();
  } catch (...) {
    pop_frame();
    undo(frame);
    throw;
  }
  pop_frame();
  return frame;
}

Frame witness(const std::function<void()>& body) {
  Frame frame;
  frame.since = current_stamp();
  frame.has_older = true;
  push_frame(frame);
  try {
    body();
  } catch (...) {
    pop_frame();
    throw;
  }
  pop_frame();
  return frame;
}

Frame record(const std::function<void()>& body) {
  Frame frame;
  frame.since = -1;
  frame.has_writes = true;
  push_frame(frame);
  try {
    body();
  } catch (...) {
    pop_frame();
    throw;
  }
  pop_frame();
  return frame;
}

std::size_t frame_depth() { return g_frames.size(); }

}  // namespace runtime
}  // namespace prometheus
