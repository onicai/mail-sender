#include "ses.h"

#include <utility>

#include "aws.h"
#include "json.h"
#include "names.h"
#include "settings.h"

namespace ses {

namespace {

const size_t k_tokens = 3;

// Sends the request, and replies as the header says. `fine` is an error that
// means that there is nothing left to do.
IC_Task<std::string> done(std::string method, std::string path,
                          std::string body, std::string fine) {
  aws::Request request;
  request.service = "ses";
  request.method = std::move(method);
  request.path = std::move(path);
  if (!body.empty()) request.headers["content-type"] = "application/json";
  request.body = std::move(body);
  const aws::Answer answer = co_await aws::call(std::move(request));
  if (answer.kind == aws::Answer::Kind::NotMade)
    co_return "there is no key, or too few cycles for a call";
  if (answer.kind == aws::Answer::Kind::Unclear)
    co_return "Amazon gives no clear answer";
  if (answer.status < 300 || (!fine.empty() && answer.error == fine))
    co_return "";
  co_return "HTTP " + std::to_string(answer.status) + " " + answer.error;
}

std::string arn(const std::string &resource) {
  const Settings s = settings::get();
  return "arn:aws:ses:" + s.region + ":" + s.account + ":" + resource;
}

IC_Task<std::string> let_use(std::string tenant, std::string resource) {
  co_return co_await done("POST", "/v2/email/tenants/resources",
                          "{\"TenantName\":" + json::quote(tenant) +
                              ",\"ResourceArn\":" + json::quote(arn(resource)) +
                              "}",
                          "AlreadyExistsException");
}

bool valid_token(const std::string &token) {
  // A name of one label
  return token.find('.') == std::string::npos && token.size() >= 8 &&
         names::valid_domain(token + ".example");
}

// The values end in a name of Amazon's, whatever the answer says
bool valid_zone(const std::string &zone) {
  const std::string end = ".amazonses.com";
  return names::valid_domain(zone) && zone.size() > end.size() &&
         zone.compare(zone.size() - end.size(), end.size(), end) == 0;
}

Identity identity(const json::Value &body) {
  Identity out;
  const json::Value &dkim = body["DkimAttributes"];
  out.verified =
      body["VerifiedForSendingStatus"].yes && dkim["Status"].text == "SUCCESS";
  out.zone = dkim["SigningHostedZone"].text;
  if (out.zone.empty()) out.zone = "dkim.amazonses.com";
  for (const json::Value &token : dkim["Tokens"].items) {
    if (valid_token(token.text)) out.tokens.push_back(token.text);
  }
  return out;
}

IC_Task<std::optional<Identity>> read(std::string domain, bool all_nodes) {
  aws::Request request;
  request.service = "ses";
  request.path = "/v2/email/identities/" + domain;
  request.all_nodes = all_nodes;
  const aws::Answer answer = co_await aws::call(std::move(request));
  if (answer.kind != aws::Answer::Kind::Answered) co_return std::nullopt;
  if (answer.status == 404) {
    Identity none;
    none.gone = true;
    co_return none;
  }
  if (answer.status != 200) co_return std::nullopt;
  const std::optional<json::Value> body = json::parse(answer.body);
  if (!body) co_return std::nullopt;
  // Amazon could not look, which says nothing about the records
  if (!all_nodes &&
      (*body)["DkimAttributes"]["Status"].text == "TEMPORARY_FAILURE")
    co_return std::nullopt;
  co_return identity(*body);
}

} // namespace

std::string where() {
  const Settings s = settings::get();
  if (s.account.empty() || s.configuration_set.empty()) return "";
  return s.region + " " + s.account + " " + s.configuration_set;
}

IC_Task<std::string> make_identity(std::string domain) {
  const std::string made =
      co_await done("POST", "/v2/email/identities",
                    "{\"EmailIdentity\":" + json::quote(domain) + "}",
                    "AlreadyExistsException");
  if (!made.empty()) co_return made;
  // Bounces go to Amazon under the customer's own name, once its records exist
  co_return co_await done(
      "PUT", "/v2/email/identities/" + domain + "/mail-from",
      R"({"BehaviorOnMxFailure":"USE_DEFAULT_VALUE","MailFromDomain":)" +
          json::quote("bounces." + domain) + "}",
      "");
}

IC_Task<std::string> delete_identity(std::string domain) {
  co_return co_await done("DELETE", "/v2/email/identities/" + domain, "",
                          "NotFoundException");
}

IC_Task<std::string> make_tenant(std::string name) {
  co_return co_await done("POST", "/v2/email/tenants",
                          "{\"TenantName\":" + json::quote(name) + "}",
                          "AlreadyExistsException");
}

IC_Task<std::string> delete_tenant(std::string name) {
  co_return co_await done("POST", "/v2/email/tenants/delete",
                          "{\"TenantName\":" + json::quote(name) + "}",
                          "NotFoundException");
}

IC_Task<std::optional<bool>> tenant_paused(std::string name) {
  aws::Request request;
  request.service = "ses";
  request.method = "POST";
  request.path = "/v2/email/tenants/get";
  request.headers["content-type"] = "application/json";
  request.body = "{\"TenantName\":" + json::quote(name) + "}";
  const aws::Answer answer = co_await aws::call(std::move(request));
  if (answer.kind != aws::Answer::Kind::Answered || answer.status != 200)
    co_return std::nullopt;
  const json::Value body = json::parse(answer.body).value_or(json::Value{});
  const std::string status = body["Tenant"]["SendingStatus"].text;
  if (status.empty()) co_return std::nullopt;
  co_return status == "DISABLED";
}

IC_Task<std::string> let_send(std::string tenant, std::string domain,
                              std::string configuration_set) {
  const std::string problem = co_await let_use(tenant, "identity/" + domain);
  if (!problem.empty()) co_return problem;
  // Amazon takes a tenant's mail only with a set that the tenant may use
  co_return co_await let_use(tenant, "configuration-set/" + configuration_set);
}

IC_Task<std::string> let_send_no_more(std::string tenant, std::string domain) {
  co_return co_await done(
      "POST", "/v2/email/tenants/resources/delete",
      "{\"TenantName\":" + json::quote(tenant) +
          ",\"ResourceArn\":" + json::quote(arn("identity/" + domain)) + "}",
      "NotFoundException");
}

IC_Task<std::optional<Identity>> read_tokens(std::string domain) {
  const std::optional<Identity> found = co_await read(domain, true);
  if (!found || found->tokens.size() != k_tokens || !valid_zone(found->zone))
    co_return std::nullopt;
  co_return found;
}

IC_Task<std::optional<Identity>> read_verified(std::string domain) {
  co_return co_await read(domain, false);
}

std::string bounce_host() {
  return "feedback-smtp." + settings::get().region + ".amazonses.com";
}

IC_HttpOutcallResponse agreed(const IC_HttpOutcallResponse &response) {
  IC_HttpOutcallResponse out;
  out.status = response.status;
  if (response.status != 200) return out;
  const Identity found = identity(
      json::parse(std::string(response.body.begin(), response.body.end()))
          .value_or(json::Value{}));
  std::string body =
      "{\"DkimAttributes\":{\"SigningHostedZone\":" + json::quote(found.zone) +
      ",\"Tokens\":[";
  for (size_t i = 0; i < found.tokens.size(); ++i)
    body += (i > 0 ? "," : "") + json::quote(found.tokens[i]);
  body += "]}}";
  out.body.assign(body.begin(), body.end());
  return out;
}

} // namespace ses
