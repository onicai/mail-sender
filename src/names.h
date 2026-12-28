// Names of domains and mail addresses

#pragma once

#include <string>

namespace names {

// Two labels or more, each of lower-case letters, digits and -, 253 characters
// at most
bool valid_domain(const std::string &name);

// The part of an address before the @, as our mail servers have it
bool valid_username(const std::string &name);

// An address that Amazon can take: plain ASCII, and nothing that could start a
// second address or a header line
bool valid_address(const std::string &address);

// Text from Amazon without what looks like a mail address or is not printable,
// 300 characters at most
std::string cleaned(const std::string &text);

} // namespace names
