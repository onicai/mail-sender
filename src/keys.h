// The keys to Amazon. A secret comes in once, through add(), and is only used
// by sign(), in keys.cpp: nothing gives it back, and no text names it
// (test/test_secret.py).
//
// Amazon allows two keys at once, so that a new one can be tried while the old
// one still works.

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "sigv4.h"

namespace keys {

struct Info {
  std::string id;
  int64_t added_ns;
  bool used; // the one that signs
};

std::vector<Info> list();

// Keeps the key, not used yet. Replies why it refuses it, or empty.
std::string add(const std::string &id, const std::string &secret);

bool known(const std::string &id);
// When it was handed in: another time is another secret, also with the same id.
// Empty when it is not here.
std::optional<int64_t> added(const std::string &id);
bool used(const std::string &id);
std::string in_use();            // the id of the one that signs, or empty
void use(const std::string &id); // from now on, instead of the other one
bool remove(const std::string &id);

// The key's id with only its last 4 characters, for the log
std::string short_id(const std::string &id);

// The Authorization header of the request, by the key in use or by the one with
// this id. Null without such a key.
std::optional<std::string> sign(const sigv4::Request &request,
                                const sigv4::Scope &scope,
                                const std::string &id = "");

} // namespace keys
