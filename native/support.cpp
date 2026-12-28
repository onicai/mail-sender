#include "support.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unistd.h> // mkdtemp

#include "ic_api.h"

namespace native {
namespace {

MockIC *g_mock_ic = nullptr;
std::string g_did;
std::filesystem::path g_dir; // this run's, removed at exit
std::string g_said;
int g_failed = 0;

const char *const k_ic = "aaaaa-aa";
const char *const k_outcall = "http_request";

// A test that can't go on
[[noreturn]] void fail(const std::string &test, const std::string &why) {
  std::cout << "\nTest: '" << test << "' Failed\n" << why << '\n';
  std::exit(1);
}

// Runs didc with `input` on stdin, and returns what it prints
std::string didc(const std::string &test, const std::string &options,
                 const std::string &input) {
  const std::filesystem::path in = g_dir / "didc.in";
  std::ofstream(in) << input;
  const std::string command = "didc " + options + " < '" + in.string() + "'";
  FILE *pipe = popen(command.c_str(), "r");
  if (pipe == nullptr) fail(test, "cannot run: " + command);
  std::string out;
  std::array<char, 4096> buffer{};
  size_t n = 0;
  while ((n = fread(buffer.data(), 1, buffer.size(), pipe)) > 0)
    out.append(buffer.data(), n);
  if (pclose(pipe) != 0) fail(test, "didc failed on: " + input);
  while (!out.empty() && (out.back() == '\n' || out.back() == ' '))
    out.pop_back();
  return out;
}

} // namespace

void setup(MockIC &mock_ic, const std::string &did) {
  g_mock_ic = &mock_ic;
  g_did = std::filesystem::absolute(did).string();
  std::string dir =
      (std::filesystem::temp_directory_path() / "mail-sender-native-XXXXXX")
          .string();
  if (!mkdtemp(dir.data())) fail("setup", "no temporary directory: " + dir);
  g_dir = dir;
  std::atexit([] { std::filesystem::remove_all(g_dir); });
  std::filesystem::current_path(g_dir);
}

std::string encoded(const std::string &test, const std::string &method,
                    const std::string &args) {
  return didc(test, "encode -d '" + g_did + "' -m " + method, args);
}

std::string decoded(const std::string &test, const std::string &method,
                    const std::string &reply) {
  const std::string text =
      reply.empty()
          ? ""
          : didc(test, "decode -d '" + g_did + "' -m " + method, reply);
  g_said += text + "\n";
  return text;
}

std::string call(const std::string &test, Method fn, const std::string &method,
                 const std::string &args, const std::string &caller) {
  std::string reply;
  g_mock_ic->run_test(test, fn, encoded(test, method, args), "", false, caller,
                      &reply);
  check(test, !reply.empty(), "no reply of " + method);
  return decoded(test, method, reply);
}

void traps(const std::string &test, Method fn, const std::string &method,
           const std::string &args, const std::string &trap,
           const std::string &caller) {
  g_mock_ic->run_trap_test(test, fn, encoded(test, method, args), true, caller,
                           trap);
}

void check(const std::string &test, bool ok, const std::string &why) {
  if (ok) return;
  ++g_failed;
  std::cout << "\nCHECK FAILED: " << test << "\n"
            << why.substr(0, 5000) << '\n';
}

int failed_checks() {
  std::cout << "\nFailed checks: " << g_failed << '\n';
  return g_failed;
}

void expect(const std::string &test, const std::string &text,
            const std::string &part) {
  check(test, text.find(part) != std::string::npos,
        "Expected:\n  " + part + "\nin:\n  " + text);
}

void expect_not(const std::string &test, const std::string &text,
                const std::string &part) {
  check(test, text.find(part) == std::string::npos,
        "Did not expect:\n  " + part + "\nin:\n  " + text);
}

void amazon_says(int status, const std::string &body,
                 const std::string &error) {
  std::vector<CandidType> headers;
  const auto header = [](const std::string &name, const std::string &value) {
    CandidTypeRecord r;
    r.append("name", CandidTypeText{name});
    r.append("value", CandidTypeText{value});
    return r;
  };
  if (!error.empty())
    headers.push_back(header("x-amzn-ErrorType", error + ":http://a.example/"));
  CandidTypeRecord r;
  r.append("status", CandidTypeNat{static_cast<__uint128_t>(status)});
  r.append("headers", CandidTypeVecOf(header("", ""), headers));
  r.append("body",
           CandidTypeVecNat8{std::vector<uint8_t>(body.begin(), body.end())});
  CandidArgs args;
  args.append(r);
  g_mock_ic->expect_call(k_ic, k_outcall,
                         MockIC::MockResponse::reply(
                             CandidSerialize(args).get_B().as_hex_string()));
}

void amazon_is_silent() {
  g_mock_ic->expect_call(k_ic, k_outcall,
                         MockIC::MockResponse::reject(2, "Timeout expired"));
}

std::string last_request() {
  const std::string hex = g_mock_ic->last_call_arg_hex(k_ic, k_outcall);
  std::string out;
  for (size_t i = 0; i + 1 < hex.size(); i += 2)
    out += static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16));
  return out;
}

bool asked_amazon() {
  return !g_mock_ic->last_call_arg_hex(k_ic, k_outcall).empty();
}

const std::string &everything_said() { return g_said; }

} // namespace native
