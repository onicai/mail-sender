// The canister's code as a native executable, on the toolchain's Mock IC. Build
// and run it with `make test-native`. The groups share one canister, in this
// order.

#include <exception>
#include <iostream>

#include "api.h"
#include "support.h"

int main() {
  MockIC mock_ic(false); // go on after a failed test
  native::setup(mock_ic, "test/mail-sender-test.did");
  mock_ic.run_test("init", canister_init, "4449444c0000", "", false,
                   native::CONTROLLER);
  bool ended = false;
  try {
    test_parts();
    test_controllers(mock_ic);
    test_keys(mock_ic);
    test_mails(mock_ic);
    test_domains(mock_ic);
    test_reports(mock_ic);
    ended = true;
  } catch (const std::exception &e) { // after a failed check
    std::cout << "\nThe tests ended early: " << e.what() << '\n';
  }
  const int failed = mock_ic.test_summary();
  return failed + native::failed_checks() == 0 && ended ? 0 : 1;
}
