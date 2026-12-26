// Whether any mail may leave at all. A controller can close it for everybody,
// and it closes by itself when Amazon gives no clear answer or refuses us: only
// the mails that are under way then stay in doubt. A small question to Amazon
// that sends nothing opens it again.

#pragma once

#include <cstdint>
#include <string>

#include "ic_api.h"
#include "ic_async.h"

namespace gate {

// What ask replies when Amazon says nothing of use
extern const char *const k_no_answer;

// By a controller, until they open it again; empty opens it
void stop(const std::string &why);
std::string stopped();

// By itself. `why` is for the log.
void close(const std::string &why);
std::string closed(); // why, or empty
void open();

// Whether it is time to ask Amazon again. The one that asks calls ask().
bool ask_due();

// Asks Amazon how our account is, by the key in use or by the one with this id,
// and keeps the answer. Replies why we can't send, or empty; that opens the
// gate, when it asked by the key in use.
IC_Task<std::string> ask(std::string key_id);

} // namespace gate
