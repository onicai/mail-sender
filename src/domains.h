// The domains that the mail servers send for: who may, and which DNS records it
// takes. A mail server may send for a domain when
//
// 1. it is a customer (customers.h),
// 2. the file on the domain names it (site.h), and
// 3. the domain's DKIM records are there and Amazon found them.
//
// This is looked at when a mail server asks, and each day.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ic_api.h"
#include "ic_async.h"

namespace domains {

struct Record {
  std::string name;
  std::string kind; // CNAME, MX or TXT
  std::string value;
  bool needed;
  bool found;
};

// What a mail server hears. The states are those of RelayDomain in the .did.
struct Report {
  std::string state;
  std::string problem;
  std::vector<Record> records;
};

// Whether a mail from the domain may go out now
bool ready(const std::string &name, const std::string &canister);

// After a change of where the domains are set up: each is looked at soon, and
// nothing goes out for it before. In another place at Amazon each needs new
// records.
void look_again(bool other_place);

// One round of what is due: looks at domains, and removes what nobody uses.
// Nothing when a round is running.
IC_Async work();

// Starts the rounds, one each minute. For canister_init and
// canister_post_upgrade.
void start();

} // namespace domains
