// The queue at Amazon that holds SES's reports on our mail

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ic_api.h"
#include "ic_async.h"

namespace queue {

// Why the last receive() failed, for the log
std::string problem();

struct Message {
  std::string body;
  std::string receipt; // to delete it
};

// Up to 10 messages, which nobody else gets for a while; null without a clear
// answer. A message that is not removed comes back.
IC_Task<std::optional<std::vector<Message>>> receive();
IC_Task<void> remove(std::vector<Message> messages);

} // namespace queue
