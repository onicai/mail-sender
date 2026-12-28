// The signature, the JSON and the names, without a call

#include "json.h"
#include "names.h"
#include "sha256.h"
#include "sigv4.h"
#include "support.h"

using native::check;

namespace {

std::string payload(const std::string &body) {
  return sha256_hex(reinterpret_cast<const uint8_t *>(body.data()),
                    body.size());
}

void signs(const std::string &test, sigv4::Request request,
           const std::string &service, const std::string &signed_headers,
           const std::string &signature) {
  request.headers["x-amz-date"] = "20150830T123600Z";
  const std::string got = sigv4::authorization(request, {"us-east-1", service},
                                               "AKIDEXAMPLE", native::SECRET);
  const std::string want = "AWS4-HMAC-SHA256 Credential=AKIDEXAMPLE/20150830/"
                           "us-east-1/" +
                           service +
                           "/aws4_request, SignedHeaders=" + signed_headers +
                           ", Signature=" + signature;
  check(test, got == want, "got\n  " + got + "\nnot\n  " + want);
}

} // namespace

void test_parts() {
  // Amazon's published examples: get-vanilla, post-vanilla and
  // post-x-www-form-urlencoded of its Signature Version 4 test suite, and the
  // ListUsers request of its general reference
  sigv4::Request get;
  get.method = "GET";
  get.path = "/";
  get.headers["host"] = "example.amazonaws.com";
  get.payload_sha256 = payload("");
  signs("a GET is signed as in Amazon's example", get, "service",
        "host;x-amz-date",
        "5fa00fa31553b73ebf1942676e86291e8372ff2a2260956d9b8aae1d763fbf31");

  sigv4::Request post = get;
  post.method = "POST";
  signs("a POST is signed as in Amazon's example", post, "service",
        "host;x-amz-date",
        "5da7c1a2acd57cee7505fc6676e4e544621c30862966e37dddb68e92efbe5d6b");

  sigv4::Request form = post;
  form.headers["content-type"] = "application/x-www-form-urlencoded";
  form.payload_sha256 = payload("Param1=value1");
  signs("a body is signed as in Amazon's example", form, "service",
        "content-type;host;x-amz-date",
        "ff11897932ad3f4e8b18135d722051e5ac45fc38421b1da7b9d196a0fe09473a");

  sigv4::Request users;
  users.method = "GET";
  users.path = "/";
  users.query = "Action=ListUsers&Version=2010-05-08";
  users.headers["host"] = "iam.amazonaws.com";
  users.headers["content-type"] =
      "application/x-www-form-urlencoded; charset=utf-8";
  users.payload_sha256 = payload("");
  signs("a query is signed as in Amazon's example", users, "iam",
        "content-type;host;x-amz-date",
        "5d672d79c15b13162d9279b0855cfba6789a8edb4c82c400e06b5924a6f2b5d7");

  {
    const std::string test = "a time as Amazon writes it";
    const int64_t s = 1'000'000'000;
    check(test, sigv4::timestamp(0) == "19700101T000000Z", "1970");
    check(test, sigv4::timestamp(1'440'938'160 * s) == "20150830T123600Z",
          sigv4::timestamp(1'440'938'160 * s));
    check(test, sigv4::timestamp(1'709'251'199 * s + 5) == "20240229T235959Z",
          "a leap day");
    check(test, sigv4::timestamp(1'735'689'599 * s) == "20241231T235959Z",
          "the end of a year");
  }
  {
    const std::string test = "JSON is written and read";
    const std::string odd = "a\"b\\c\n\t\x01 \xc3\xa9 \xf0\x9f\x98\x80";
    const auto back = json::parse(json::quote(odd));
    check(test, back && back->text == odd, "not the same text");
    const auto escaped = json::parse(R"("\u00e9\ud83d\ude00\/")");
    check(test, escaped && escaped->text == "\xc3\xa9\xf0\x9f\x98\x80/",
          "escapes");
    const auto value =
        json::parse(R"( {"a": [0, -2.5e+1, true, null], "b": {"c": "d"}} )");
    check(test,
          value && (*value)["a"].items.size() == 4 &&
              (*value)["a"].items[1].number == -25 &&
              (*value)["b"]["c"].text == "d" && (*value)["x"]["y"].text.empty(),
          "values");
  }
  {
    const std::string test = "text that is no JSON is refused";
    for (const char *bad :
         {"", "{", "[1,]", "{\"a\"}", "\"\\ud800\"", "\"\\ud800\\u0041\"",
          "tru", "1 2", "\"a\nb\"", "\"\\x\"", "{\"a\":1,}", "-", "+1", "01",
          "1.", ".5", "1e", "\"\\u12"})
      check(test, !json::parse(bad), bad);
    check(test, !json::parse(std::string(100'000, '[')), "nested too deep");
  }
  {
    const std::string test = "addresses";
    for (const char *good : {"a@b.example", "A.b+c@Sub.Example.com",
                             "o'neil=x@xn--bcher-kva.example"})
      check(test, names::valid_address(good), good);
    for (const char *bad :
         {"", "a", "@b.example", "a@", "a@b", "a b@c.example",
          "a@b.example,c@d.example", "a@b.example\r\nBcc: c@d.example",
          "<a@b.example>", ".a@b.example", "a..b@c.example", "a@-b.example",
          "a@b..example", "\"a\"@b.example", "\xc3\xa9@b.example"})
      check(test, !names::valid_address(bad), bad);
  }
  {
    const std::string test = "Amazon's words are cleaned";
    check(test,
          names::cleaned("Address <Bob@b.example> is\n\x01 bad, a@b.c") ==
              "Address (address) is bad, (address)",
          names::cleaned("Address <Bob@b.example> is\n\x01 bad, a@b.c"));
    for (const char *other :
         {"no us\xc3\xa9r@b.example", "no bob@ex\xc3\xa4mple.example"})
      check(test, names::cleaned(other) == "no (address)",
            names::cleaned(other));
    check(test, names::cleaned("caf\xc3\xa9 bar") == "caf bar", "no address");
    check(test, names::cleaned(std::string(1000, 'x')).size() == 300, "length");
  }
}
