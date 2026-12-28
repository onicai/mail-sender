// Who may call what, and the settings

#include "api.h"
#include "support.h"

using native::CONTROLLER;
using native::CUSTOMER;
using native::expect;
using native::STRANGER;

void test_controllers(MockIC &) {
  const std::string who = "principal \"" + CUSTOMER + "\"";
  const std::string only = "controllers only";
  const std::string page = "(record { before = null; limit = 10 })";
  for (const std::string &caller : {STRANGER, CUSTOMER}) {
    const std::string test = "only controllers";
    TRAPS(test, set_key,
          "(record { access_key_id = \"a\"; secret_access_key = \"b\" })", only,
          caller);
    TRAPS(test, test_key, "(\"a\")", only, caller);
    TRAPS(test, remove_key, "(\"a\")", only, caller);
    TRAPS(test, set_customer,
          "(" + who + ", record { trusted = true; per_day = 0 })", only,
          caller);
    TRAPS(test, remove_customer, "(" + who + ")", only, caller);
    TRAPS(test, stop_sending, "(null, \"x\")", only, caller);
    TRAPS(test, allow_sending, "(null)", only, caller);
    TRAPS(test, get_settings, "()", only, caller);
    TRAPS(test, status, "()", only, caller);
    native::traps(test, customers_list, "customers", "()", only, caller);
    native::traps(test, domains_list, "domains", "(" + who + ")", only, caller);
    native::traps(test, mails_list, "mails", page, only, caller);
    native::traps(test, log_lines, "log", page, only, caller);
  }

  {
    const std::string test = "the settings are kept";
    std::string s = CALL(test, get_settings, "()");
    expect(test, s, "region = \"us-east-2\"");
    const size_t at = s.find("us-east-2");
    s.replace(at, 9, "eu-west-1");
    CALL(test, set_settings, s);
    expect(test, CALL(test, get_settings, "()"), "region = \"eu-west-1\"");
    // The quota there is not known
    expect(test, CALL(test, status, "()"), "waiting = \"Amazon was not asked");

    std::string days = s;
    const size_t number = days.find(" key_days = ") + 12;
    days.replace(number, days.find(' ', number) - number, "36_501");
    TRAPS("days that don't fit", set_settings, days, "36500");

    // Where the mail goes is made from the region
    for (const char *bad : {"", "evil.example/", "a b", "-x"}) {
      std::string wrong = s;
      wrong.replace(at, 9, bad);
      TRAPS("a region that is none", set_settings, wrong, "the region");
    }
    s.replace(at, 9, "us-east-2");
    CALL(test, set_settings, s);
  }
  TRAPS("a stop needs a reason", stop_sending, "(null, \"\")", "say why");
  TRAPS("a customer that is none", remove_customer, "(" + who + ")",
        "no such customer");
}
