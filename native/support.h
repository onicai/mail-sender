// Helpers for the native tests: a method gets its argument and gives its reply
// as Candid text, through didc and the test build's .did file

#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "mock_ic.h"

namespace native {

const std::string CONTROLLER{MOCKIC_CONTROLLER};
const std::string CUSTOMER = "5ugrv-zqaaa-aaaag-acfna-cai";
const std::string STRANGER =
    "fi5vb-dqbae-aqcai-baeaq-caiba-eaqca-ibaea-qcaib-aeaqc-aibae-aqe";

// The key of Amazon's published examples
const std::string KEY_ID = "AKIDEXAMPLEAKIDEXAMPLE";
const std::string SECRET = "wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY";

using Method = void (*)();

// Remembers the .did file, and moves to a new, empty working directory
void setup(MockIC &mock_ic, const std::string &did);

std::string call(const std::string &test, Method fn, const std::string &method,
                 const std::string &args,
                 const std::string &caller = CONTROLLER);
void traps(const std::string &test, Method fn, const std::string &method,
           const std::string &args, const std::string &trap,
           const std::string &caller = CONTROLLER);
// The argument as the bytes of the call, in hex
std::string encoded(const std::string &test, const std::string &method,
                    const std::string &args);
std::string decoded(const std::string &test, const std::string &method,
                    const std::string &reply);

// Unless `ok`, the run fails at its end, so that one run shows all failures
void check(const std::string &test, bool ok, const std::string &why);
void expect(const std::string &test, const std::string &text,
            const std::string &part);
void expect_not(const std::string &test, const std::string &text,
                const std::string &part);

int failed_checks();

// What every HTTPS outcall gets from now on
void amazon_says(int status, const std::string &body,
                 const std::string &error = "");
void amazon_is_silent();
// The last outcall's argument, as text with all its bytes
std::string last_request();
// Whether the last call made an outcall
bool asked_amazon();

// Every reply so far, to look for what must be in none. Without the text of the
// traps: the mock doesn't hand it out.
const std::string &everything_said();

} // namespace native

#define CALL(test, method, ...) native::call(test, method, #method, __VA_ARGS__)
#define TRAPS(test, method, ...)                                               \
  native::traps(test, method, #method, __VA_ARGS__)

void test_parts();
void test_controllers(MockIC &mock_ic);
void test_keys(MockIC &mock_ic);
void test_mails(MockIC &mock_ic);
void test_domains(MockIC &mock_ic);
void test_reports(MockIC &mock_ic);
