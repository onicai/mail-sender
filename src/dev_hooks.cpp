// Test builds only (build/mail-sender-test.wasm); never deploy one

#ifdef MAIL_SENDER_TEST_HOOKS

#include <string>

#include "api.h"
#include "aws.h"
#include "database.h"
#include "ic_api.h"

namespace {
void require_controller(IC_API &ic_api) {
  if (!ic_api.is_controller(ic_api.get_caller()))
    IC_API::trap("controllers only");
}
} // namespace

// Where the tests' own server stands in for Amazon
void dev_server() {
  IC_API ic_api(CanisterUpdate{std::string(__func__)}, false);
  require_controller(ic_api);
  std::string url;
  ic_api.from_wire(CandidTypeText{&url});
  aws::set_test_server(url);
  ic_api.to_wire();
}

// Makes the domain this canister's, in this state
void dev_domain() {
  IC_API ic_api(CanisterUpdate{std::string(__func__)}, false);
  require_controller(ic_api);
  std::string canister, name, state;
  CandidArgs args;
  args.append(CandidTypePrincipal{&canister});
  args.append(CandidTypeText{&name});
  args.append(CandidTypeText{&state});
  ic_api.from_wire(args);
  database::run("INSERT OR REPLACE INTO domains(name, canister, state) "
                "VALUES(?, ?, ?)",
                name, canister, state);
  ic_api.to_wire();
}

// Its clock is later by so many seconds, from now on
void dev_clock() {
  IC_API ic_api(CanisterUpdate{std::string(__func__)}, false);
  require_controller(ic_api);
  uint64_t seconds = 0;
  ic_api.from_wire(CandidTypeNat64{&seconds});
  database::shift_clock(static_cast<int64_t>(seconds));
  ic_api.to_wire();
}

#endif
