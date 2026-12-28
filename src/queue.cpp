#include "queue.h"

#include <utility>

#include "aws.h"
#include "json.h"
#include "settings.h"

namespace queue {

namespace {

const int k_most = 10; // Amazon's limit
std::string g_problem;

std::string url() {
  const Settings s = settings::get();
  return "\"QueueUrl\":" +
         json::quote("https://sqs." + s.region + ".amazonaws.com/" + s.account +
                     "/" + s.queue);
}

IC_Task<std::optional<json::Value>> call(std::string action, std::string body,
                                         uint64_t max_response_bytes) {
  aws::Request request;
  request.service = "sqs";
  request.method = "POST";
  request.headers["content-type"] = "application/x-amz-json-1.0";
  request.headers["x-amz-target"] = "AmazonSQS." + action;
  request.body = std::move(body);
  request.max_response_bytes = max_response_bytes;
  const aws::Answer answer = co_await aws::call(std::move(request));
  if (answer.kind != aws::Answer::Kind::Answered || answer.status != 200) {
    g_problem =
        answer.kind == aws::Answer::Kind::NotMade
            ? "there is no key, or too few cycles for a call"
            : "HTTP " + std::to_string(answer.status) + " " + answer.error;
    co_return std::nullopt;
  }
  g_problem = "an answer that makes no sense";
  co_return json::parse(answer.body);
}

} // namespace

std::string problem() { return g_problem; }

IC_Task<std::optional<std::vector<Message>>> receive() {
  const std::optional<json::Value> body = co_await call(
      "ReceiveMessage",
      "{" + url() + ",\"MaxNumberOfMessages\":" + std::to_string(k_most) + "}",
      2'000'000);
  if (!body) co_return std::nullopt;
  std::vector<Message> out;
  for (const json::Value &message : (*body)["Messages"].items)
    out.push_back({message["Body"].text, message["ReceiptHandle"].text});
  co_return out;
}

IC_Task<bool> remove(std::vector<Message> messages) {
  std::string entries;
  for (size_t i = 0; i < messages.size(); ++i)
    entries += (i > 0 ? ",{\"Id\":\"" : "{\"Id\":\"") + std::to_string(i) +
               "\",\"ReceiptHandle\":" + json::quote(messages[i].receipt) + "}";
  const std::optional<json::Value> body =
      co_await call("DeleteMessageBatch",
                    "{" + url() + ",\"Entries\":[" + entries + "]}", 65'536);
  if (!body) co_return false;
  // Amazon says 200 also when it deleted none
  g_problem = "Amazon kept some of them";
  co_return (*body)["Failed"].items.empty();
}

} // namespace queue
