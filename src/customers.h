// The mail servers that may send, and how much each may send

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ic_api.h"
#include "ic_async.h"

struct Customer {
  std::string canister;
  int64_t since_ns{0};
  bool trusted{false};    // no first period
  uint64_t per_day{0};    // a limit of its own, or 0
  uint64_t people{0};     // as its last mail said
  std::string stopped;    // why it may not send now, or empty
  bool by_hand{false};    // false: it is the manager's
  int64_t checked_ns{0};  // when the manager last said so, 0: no longer
  int64_t forgiven_ns{0}; // bounces and complaints before it don't count
};

namespace customers {

// Whether the manager gave it up, or there is no manager any more. It then may
// not send.
bool dropped(const Customer &customer);

std::optional<Customer> find(const std::string &canister);
std::vector<Customer> list();

// Whether it may send, by the list here and by the manager, which is asked once
// a day for each. Adds what the manager says. One that it gives up may not send,
// but stays in the list, with its stop.
enum class Admitted {
  Yes,
  No,
  Unclear, // the manager gave no answer
};
IC_Task<Admitted> admit(std::string canister);

// After a change of the manager: the new one is asked about everybody at their
// next mail or look
void other_manager();

// Adds it by hand, or changes these two. Without a manager it is by hand from
// then on.
void put(const std::string &canister, bool trusted, uint64_t per_day);
bool remove(const std::string &canister);
void set_people(const std::string &canister, uint64_t people);

// Empty: it may send again, and what bounced before is forgiven. Replies whether there is such a customer.
bool stop(const std::string &canister, const std::string &why);

// Recipients in 24 hours
uint64_t limit(const Customer &customer);
uint64_t used(const std::string &canister);
uint64_t total_limit();
uint64_t total_used();

} // namespace customers
