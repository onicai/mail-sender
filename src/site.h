// The file on a domain that names its mail server. The gateway for incoming mail
// goes by the same file: who gets the domain's mail may send for it.

#pragma once

#include <string>

#include "ic_api.h"
#include "ic_async.h"

namespace site {

struct Named {
  bool answered{false}; // false: the website could not be read
  std::string canister; // empty: it has no such file, or one that names nobody
};

std::string file_url(const std::string &domain);

// All nodes read it and must agree
IC_Task<Named> read(std::string domain);

// Of the website's answer, what every node agrees on
IC_HttpOutcallResponse agreed(const IC_HttpOutcallResponse &response);

} // namespace site
