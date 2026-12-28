#include "settings.h"

#include <algorithm>
#include <cstdlib>

#include "database.h"
#include "ic_api.h"
#include "names.h"

namespace settings {

namespace {

const uint64_t k_most = 1'000'000;
// In nanoseconds, a hundred years still fit into 64 bits
const uint64_t k_most_days = 36'500;

bool all_of(const std::string &text, const char *extra) {
  return std::all_of(text.begin(), text.end(), [&](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') ||
           std::string(extra).find(c) != std::string::npos;
  });
}

} // namespace

std::vector<std::pair<const char *, std::string *>> texts(Settings &s) {
  return {{"region", &s.region},
          {"account", &s.account},
          {"configuration_set", &s.configuration_set},
          {"manager", &s.manager},
          {"queue", &s.queue},
          {"alarm_from", &s.alarm_from},
          {"alarm_to", &s.alarm_to}};
}

std::vector<std::pair<const char *, uint64_t *>> numbers(Settings &s) {
  return {{"first_days", &s.first_days},
          {"first_base", &s.first_base},
          {"first_per_person", &s.first_per_person},
          {"first_most", &s.first_most},
          {"base", &s.base},
          {"per_person", &s.per_person},
          {"most", &s.most},
          {"total_per_day", &s.total_per_day},
          {"total_percent", &s.total_percent},
          {"bounces", &s.bounces},
          {"bounces_percent", &s.bounces_percent},
          {"complaints", &s.complaints},
          {"low_cycles_t", &s.low_cycles_t},
          {"doubt_minutes", &s.doubt_minutes},
          {"key_days", &s.key_days}};
}

Settings get() {
  Settings s;
  database::Query query("SELECT name, value FROM vals WHERE name LIKE 'set.%'");
  while (query.next()) {
    const std::string name = query.text(0).substr(4);
    for (const auto &[key, value] : texts(s)) {
      if (name == key) *value = query.text(1);
    }
    for (const auto &[key, value] : numbers(s)) {
      if (name == key)
        *value = std::strtoull(query.text(1).c_str(), nullptr, 10);
    }
  }
  return s;
}

std::string set(Settings s) {
  // The region becomes a part of the address that gets every mail
  if (s.region.empty() || s.region.size() > 32 || !all_of(s.region, "-") ||
      s.region.front() == '-')
    return "the region is no name of an Amazon region";
  if (s.configuration_set.size() > 64 || !all_of(s.configuration_set, "-_"))
    return "the configuration set has a wrong name";
  if (!s.account.empty() &&
      (s.account.size() != 12 ||
       s.account.find_first_not_of("0123456789") != std::string::npos))
    return "the account is not 12 digits";
  // Traps when it is none
  if (!s.manager.empty()) CandidTypePrincipal{s.manager};
  for (const auto &[key, value] : numbers(s)) {
    if (*value > k_most) return std::string(key) + " is more than 1000000";
  }
  if (s.queue.size() > 80 || !all_of(s.queue, "-_"))
    return "the queue has a wrong name";
  for (const std::string *address : {&s.alarm_from, &s.alarm_to}) {
    if (!address->empty() && !names::valid_address(*address))
      return "an alarm address is not valid";
  }
  if (s.bounces == 0 || s.complaints == 0)
    return "0 bounces or complaints would pause everybody";
  if (s.first_days > k_most_days || s.key_days > k_most_days)
    return "first_days or key_days is more than 36500";
  if (s.total_percent > 100) return "total_percent is more than 100";
  if (s.doubt_minutes < 10 || s.doubt_minutes > 1440)
    return "doubt_minutes is not from 10 to 1440";
  for (const auto &[key, value] : texts(s))
    database::set_text(std::string("set.") + key, *value);
  for (const auto &[key, value] : numbers(s))
    database::set_text(std::string("set.") + key, std::to_string(*value));
  return "";
}

} // namespace settings
