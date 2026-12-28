// What the canister keeps at Amazon SES for each customer: the domain (an
// "identity") and the customer (a "tenant"). Every step can be repeated.

#pragma once

#include <optional>
#include <string>
#include <vector>

#include "ic_api.h"
#include "ic_async.h"

namespace ses {

struct Identity {
  bool gone{false};                // Amazon has no such identity
  bool verified{false};            // Amazon found the DKIM records itself
  std::vector<std::string> tokens; // three; only from read_tokens
  std::string zone;                // the CNAMEs' values are <token>.<zone>
};

// Where a domain has to be set up: our account, its region and the
// configuration set. Empty while one of them is missing.
std::string where();

// Empty when it is done, or was before. Otherwise what went wrong, for the log.
IC_Task<std::string> make_identity(std::string domain);
// Refused while a tenant may send as it
IC_Task<std::string> delete_identity(std::string domain);
IC_Task<std::string> make_tenant(std::string name);
IC_Task<std::string> delete_tenant(std::string name);
// So that this tenant may send as the domain, and with our configuration set
IC_Task<std::string> let_send(std::string tenant, std::string domain,
                              std::string configuration_set);
IC_Task<std::string> let_send_no_more(std::string tenant, std::string domain);

// Whether Amazon paused this one tenant; null without a clear answer
IC_Task<std::optional<bool>> tenant_paused(std::string name);

// Null without a clear answer.
//
// The tokens end up in a customer's DNS, and whoever chose them could sign as
// that customer. So all nodes ask for them and must agree. One node asks
// whether the domain is verified.
IC_Task<std::optional<Identity>> read_tokens(std::string domain);
IC_Task<std::optional<Identity>> read_verified(std::string domain);

// The host of the MX record for bounces
std::string bounce_host();

// Of an answer about an identity, what every node agrees on
IC_HttpOutcallResponse agreed(const IC_HttpOutcallResponse &response);

} // namespace ses
