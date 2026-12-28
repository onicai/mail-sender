// What a person of us must hear about: as a mail to the addresses in the
// settings, and always in the log

#pragma once

#include <string>

#include "customers.h"
#include "ic_api.h"
#include "ic_async.h"

namespace alarms {

// The same kind once a day at most. The text never names an address, a subject
// or a part of a mail.
void raise(const std::string &kind, const std::string &text);

// The same, for a customer that is paused. The next pause, after a person of us
// allowed it to send again, is an alarm of its own.
void paused(const Customer &customer, const std::string &text);

// Sends the mails that wait
IC_Async send();

// Looks at what needs no event: the account at Amazon (it is asked each hour),
// the cycles, and the age of the key
IC_Async look();

} // namespace alarms
