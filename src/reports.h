// What SES reports on our mail, and what we make of it: the mail server hears
// what matters to it, and a customer whose mail bounces too much is paused

#pragma once

#include <cstdint>
#include <string>

#include "ic_api.h"
#include "ic_async.h"

namespace reports {

// Reads the queue when it is time, and deals with what is there
IC_Async read_queue();

// Brings the mail servers what waits for them
void bring();

// Takes one message of the queue: a report as it is, or inside an envelope of
// SNS or EventBridge. False when it makes no sense.
bool take(const std::string &message);

// Amazon has our mail `id`, under this number of its own. Two numbers for one
// mail mean that it went twice.
void numbered(int64_t id, const std::string &amazon_id);

// Whether one of the tries of a mail left, also when its answer said no
bool any_left(const std::string &canister, const std::string &outbox_id);
// To call when the try `id` turns out to have left: marks it when another one
// left too
void count_twice(int64_t id);

// In the last 7 days
int64_t twice(); // mails that went twice
// Mails that Amazon took by the answer to us, without a report within the hour
int64_t unreported();

} // namespace reports
