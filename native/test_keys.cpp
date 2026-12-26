// The key to Amazon: how it comes in, and that it never comes out

#include "api.h"
#include "support.h"

using namespace native;

namespace {
const char *const k_account =
    R"({"SendingEnabled":true,"ProductionAccessEnabled":true,)"
    R"("EnforcementStatus":"HEALTHY","SendQuota":{"Max24HourSend":1000,)"
    R"("MaxSendRate":14,"SentLast24Hours":3}})";

std::string key(const std::string &id, const std::string &secret) {
  return "(record { access_key_id = \"" + id + "\"; secret_access_key = \"" +
         secret + "\" })";
}
} // namespace

void test_keys(MockIC &) {
  TRAPS("a key that is none", set_key, key("short", SECRET),
        "the access key id");
  TRAPS("a secret that is none", set_key, key(KEY_ID, "short"),
        "the secret access key");
  {
    const std::string test = "a key that Amazon refuses is not used";
    amazon_says(403, R"({"message":"The security token is invalid"})",
                "UnrecognizedClientException");
    const std::string reply = CALL(test, set_key, key(KEY_ID, SECRET));
    expect(test, reply, "not used");
    expect(test, reply, "UnrecognizedClientException");
    expect(test, CALL(test, status, "()"), "used = false");
  }
  TRAPS("the same key twice", set_key, key(KEY_ID, SECRET), "here already");
  {
    const std::string test = "a key without a clear answer is not used";
    amazon_is_silent();
    expect(test, CALL(test, test_key, "(\"" + KEY_ID + "\")"), "not used");
  }
  {
    const std::string test = "a key that works is used";
    amazon_says(200, k_account);
    expect(test, CALL(test, test_key, "(\"" + KEY_ID + "\")"), "is in use");
    const std::string now = CALL(test, status, "()");
    expect(test, now, "used = true");
    expect(test, now, "due = false");
    expect(test, now, "sandbox = opt false");
    expect(test, now, "HEALTHY");
    expect(test, now, "limit_today = 800"); // 80% of Amazon's 1000
    const std::string request = last_request();
    expect(test, request, "https://email.us-east-2.api.aws/v2/email/account");
    expect(test, request, "Credential=" + KEY_ID + "/");
    expect(test, request, "/us-east-2/ses/aws4_request");
    expect_not(test, request, SECRET);
  }
  {
    const std::string test = "another region has another quota";
    const std::string here = CALL(test, get_settings, "()");
    std::string there = here;
    there.replace(there.find("us-east-2"), 9, "eu-west-1");
    CALL(test, set_settings, there);
    expect(test, CALL(test, status, "()"), "limit_today = 5_000");
    CALL(test, set_settings, here);
    expect(test, CALL(test, test_key, "(\"" + KEY_ID + "\")"), "is in use");
  }
  {
    const std::string test = "a try that fails says that the key stays in use";
    amazon_is_silent();
    const std::string reply = CALL(test, test_key, "(\"" + KEY_ID + "\")");
    expect(test, reply, "Only this try failed");
    expect_not(test, reply, "remove");
    amazon_says(403, "{}", "UnrecognizedClientException");
    expect(test, CALL(test, test_key, "(\"" + KEY_ID + "\")"),
           "No mail can go out");
    amazon_says(200, k_account);
  }
  {
    const std::string test = "two keys at most, and the new one takes over";
    const std::string second = "AKIDSECONDSECOND";
    CALL(test, set_key, key(second, std::string(40, 'x')));
    TRAPS(test, set_key, key("AKIDTHIRDTHIRDTHIRD", SECRET), "two keys");
    CALL(test, remove_key, "(\"" + KEY_ID + "\")");
    CALL(test, status, "()");
    expect(test, last_request().empty() ? "none" : last_request(), "none");
    CALL(test, set_key, key(KEY_ID, SECRET));
    expect(test, last_request(), "Credential=" + KEY_ID);
    CALL(test, remove_key, "(\"" + second + "\")");
  }
  {
    const std::string test = "after 90 days a key is due";
    CALL(test, dev_clock, "(7_862_400)");
    expect(test, CALL(test, status, "()"), "due = true");
    CALL(test, dev_clock, "(0)");
  }
  {
    const std::string test = "the log knows a key by 4 characters only";
    const std::string lines = native::call(
        test, log_lines, "log", "(record { before = null; limit = 100 })");
    expect(test, lines, "the key ...MPLE");
    expect_not(test, lines, KEY_ID);
  }
}
