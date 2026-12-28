// relaySend: one mail on its way to Amazon, and what became of it.
//
// A mail's content is only in the call that brings it. It is never stored, so
// there is nothing to delete once Amazon answered.

#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace mails {

// What a mail server hears. The kinds are those of RelayStatus in the .did.
struct Status {
  std::string kind; // sent, rejected, unknown, sending or later
  std::string reason;
};

// How it stands with a mail that is known, null for one that is not
std::optional<Status> known(const std::string &canister,
                            const std::string &outbox_id);

// The mails that this canister sends at this moment
uint64_t under_way();

} // namespace mails
