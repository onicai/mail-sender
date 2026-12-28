// JSON as Amazon's services speak it. What is read comes from outside: nothing
// here traps.

#pragma once

#include <optional>
#include <string>
#include <vector>

namespace json {

// The text in quotes, escaped
std::string quote(const std::string &text);

struct Value {
  enum class Kind { Null, Bool, Number, Text, List, Object };
  Kind kind{Kind::Null};
  bool yes{false};
  double number{0};
  std::string text;
  std::vector<Value> items; // List
  // Object: the names and, at the same places, their values. A vector of pairs
  // would need the whole type before it is there.
  std::vector<std::string> names;
  std::vector<Value> values;

  // The member of this name, or a null value, also when this is no object
  const Value &operator[](const std::string &name) const;
};

// Null when it is no JSON, or nested deeper than 32. Bytes that are no UTF-8
// stay in a text as they came: names::cleaned() is for what we show.
std::optional<Value> parse(const std::string &text);

} // namespace json
