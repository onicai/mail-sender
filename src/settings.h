// What a controller can change without a new version of the canister. Every
// number that the design calls an estimate is here.

#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

struct Settings {
  std::string region{"us-east-2"};
  std::string account;           // ours at Amazon, 12 digits
  std::string configuration_set; // at Amazon; mail has no reports without it
  // The canister that knows which mail servers are ours. Without it only those
  // that a controller added may send.
  std::string manager;

  // How many recipients a customer may write to in 24 hours: base, and
  // per_person for each person on their mail server, but never more than most.
  // The first three numbers hold for the first_days days of a customer.
  uint64_t first_days{14};
  uint64_t first_base{100};
  uint64_t first_per_person{20};
  uint64_t first_most{500};
  uint64_t base{100};
  uint64_t per_person{30};
  uint64_t most{1500};

  // All customers together: this number, or this share of what Amazon allows
  // us, whichever is less
  uint64_t total_per_day{5000};
  uint64_t total_percent{80};

  uint64_t doubt_minutes{60}; // then a mail without a clear answer is unknown
  uint64_t key_days{90};      // then the key to Amazon is due for a new one
};

namespace settings {

// The fields by their names in the .did, for the calls that carry them and for
// the database
std::vector<std::pair<const char *, std::string *>> texts(Settings &s);
std::vector<std::pair<const char *, uint64_t *>> numbers(Settings &s);

Settings get();

// Replies why it refuses them, or empty
std::string set(Settings s);

} // namespace settings
