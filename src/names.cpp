#include "names.h"

#include <algorithm>

namespace names {

namespace {

bool letter_or_digit(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9');
}

// dots only between other characters
bool dots_in_place(const std::string &name) {
  return !name.empty() && name.front() != '.' && name.back() != '.' &&
         name.find("..") == std::string::npos;
}

} // namespace

bool valid_domain(const std::string &name) {
  if (name.size() > 253 || !dots_in_place(name) ||
      name.find('.') == std::string::npos)
    return false;
  size_t label = 0;
  char last = '.';
  for (const char c : name) {
    if (c == '.') {
      if (last == '-') return false;
      label = 0;
    } else {
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') ||
          (c == '-' && label == 0) || ++label > 63)
        return false;
    }
    last = c;
  }
  return last != '-';
}

bool valid_username(const std::string &name) {
  return name.size() <= 64 && dots_in_place(name) &&
         std::all_of(name.begin(), name.end(), [](char c) {
           return letter_or_digit(c) || c == '.' || c == '-' || c == '_' ||
                  c == '+';
         });
}

bool valid_address(const std::string &address) {
  const size_t at = address.rfind('@');
  if (at == std::string::npos || address.size() > 254) return false;
  const std::string local = address.substr(0, at);
  std::string domain = address.substr(at + 1);
  for (char &c : domain) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  // RFC 5322's atext and dots: no quoted local parts
  const std::string special = "!#$%&'*+-/=?^_`{|}~.";
  return local.size() <= 64 && dots_in_place(local) && valid_domain(domain) &&
         std::all_of(local.begin(), local.end(), [&](char c) {
           return letter_or_digit(c) || special.find(c) != std::string::npos;
         });
}

std::string cleaned(const std::string &text) {
  std::string out;
  size_t at = 0;
  while (at < text.size()) {
    size_t end = at;
    while (end < text.size() && static_cast<unsigned char>(text[end]) > ' ' &&
           text[end] != 0x7f)
      ++end;
    // The whole word first: an address can have other letters than ASCII's
    const std::string word = text.substr(at, end - at);
    const bool address = word.find('@') != std::string::npos;
    for (const char c : (address ? "(address)" : word) + " ") {
      if (c > ' ' && c < 0x7f) out += c;
      else if (!out.empty() && out.back() != ' ') out += ' ';
    }
    at = end + 1;
  }
  while (!out.empty() && out.back() == ' ')
    out.pop_back();
  return out.substr(0, 300);
}

} // namespace names
