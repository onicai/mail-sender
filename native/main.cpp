// The canister's code as a native executable, on the toolchain's Mock IC. Build
// and run it with `make test-native`. The groups share one canister, in this
// order.

#include "api.h"
#include "support.h"

int main() {
  MockIC mock_ic(false); // go on after a failed test
  native::setup(mock_ic, "test/mail-sender-test.did");
  mock_ic.run_test("init", canister_init, "4449444c0000", "", false,
                   native::CONTROLLER);
  test_parts();
  test_controllers(mock_ic);
  test_keys(mock_ic);
  test_mails(mock_ic);
  const int failed = mock_ic.test_summary();
  return failed + native::failed_checks() == 0 ? 0 : 1;
}
