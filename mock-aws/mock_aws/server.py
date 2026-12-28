"""The mock itself: which part answers a request, what goes wrong, and the page.

The canister's test build asks http://localhost:<port>/<host>/<path> instead of
https://<host>/<path>."""

# pylint: disable=missing-function-docstring

import json
import threading
import time
from dataclasses import asdict, dataclass, field
from fnmatch import fnmatch
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple, Union

from . import access, dns, events, model
from .ses import Mail, Ses
from .sqs import Queue

MOST_BYTES = 45 * 1024 * 1024
RESOLVERS = ("cloudflare-dns.com", "dns.quad9.net")
PAGE = Path(__file__).parent / "page.html"

# What happens to the next mails. The first five: Amazon does not take it.
FAULTS = {
    "": "nothing goes wrong",
    "refused": "refuses it",
    "throttled": "is too busy",
    "broken": "fails",
    "lost": "gives no answer",
    "no_right": "says that the key may not do this",
    "taken_broken": "takes it, and then fails",
    "taken_lost": "takes it, and gives no answer",
    "timeout": "takes it, and answers after 40 seconds",
    "slow": "takes it, and answers after 8 seconds",
    "repeated": "gets the request twice",
}


@dataclass
class Settings:  # pylint: disable=too-many-instance-attributes
    """What a test or a person can change, at any time"""

    fault: str = ""
    times: int = 0  # for how many mails; 0: until it is changed
    outcome: str = "delivered"  # or bounced, full, complained: of every mail
    reports: str = "normal"  # or twice, late (after an hour), never
    account: str = "ok"  # or paused, or suspended
    paused_tenants: List[str] = field(default_factory=list)
    sandbox: bool = False
    quota: int = 50_000
    down: List[str] = field(default_factory=list)  # hosts that give no answer
    # The records of the domains at Amazon exist by themselves
    records: bool = True
    no_records: List[str] = field(default_factory=list)  # domains without them
    # What a domain's file says: a text, or the number of an HTTP error. "*" is
    # every other domain.
    sites: Dict[str, Union[str, int]] = field(default_factory=dict)

    ALLOWED = {
        "outcome": ("delivered", "bounced", "full", "complained"),
        "reports": ("normal", "twice", "late", "never"),
        "account": ("ok", "paused", "suspended"),
        "fault": tuple(FAULTS),
    }

    def change(self, changes: Dict[str, Any]) -> None:
        for name, value in changes.items():
            now = getattr(self, name, None) if name in asdict(self) else None
            if now is None or not isinstance(value, type(now)):
                raise ValueError(f"{name}: no such setting, or a wrong value")
            inside = value.values() if isinstance(value, dict) else value
            kinds = (str, int) if name == "sites" else str
            if isinstance(value, (list, dict)) and not all(
                isinstance(one, kinds) and not isinstance(one, bool) for one in inside
            ):
                raise ValueError(f"{name}: a wrong value in it")
            if name in self.ALLOWED and value not in self.ALLOWED[name]:
                raise ValueError(f"{name}: one of {', '.join(self.ALLOWED[name])}")
        for name, value in changes.items():
            setattr(self, name, value)


# Status, headers and body, or None: the connection closes without an answer
Reply = Optional[Tuple[int, Dict[str, str], bytes]]


class Mock:  # pylint: disable=too-many-instance-attributes
    """Everything of one mock, and the HTTP server in front of it"""

    def __init__(  # pylint: disable=too-many-arguments
        self,
        port: int = 0,
        *,
        region: str = "us-east-2",
        account: str = "123456789012",
        configuration_set: str = "mail-sender",
        queue: str = "mail-sender-reports",
        envelope: str = "sns",
    ) -> None:
        self.region, self.account, self.envelope = region, account, envelope
        self.keys = {access.KEY_ID: access.SECRET}
        self.rights = access.policy(account, region, configuration_set, queue)
        self.ses = Ses(account, region, configuration_set)
        self.ses.found_records = self._found
        self.queue = Queue(account, queue)
        self.settings = Settings()
        self.requests: List[str] = []  # the last ones, for a person or a test
        self.problems: List[str] = []  # requests that Amazon would not understand
        self.outcomes: Dict[str, List[str]] = {}  # of each mail
        self.lock = threading.Lock()
        mock = self

        class Handler(BaseHTTPRequestHandler):
            """One request"""

            def handle_any(self) -> None:
                size = int(self.headers.get("content-length") or 0)
                if size > MOST_BYTES:
                    return
                body = self.rfile.read(size)
                headers = {name.lower(): value for name, value in self.headers.items()}
                reply = mock.reply(self.command, self.path, headers, body)
                if reply is None:
                    return  # HTTP/1.0: the connection closes
                status, more, data = reply
                self.send_response(status)
                for name, value in more.items():
                    self.send_header(name, value)
                self.send_header("content-length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            do_GET = do_POST = do_PUT = do_DELETE = handle_any

            def log_message(self, *_: Any) -> None:  # pylint: disable=arguments-differ
                pass

        self.server = ThreadingHTTPServer(("127.0.0.1", port), Handler)
        self.url = f"http://localhost:{self.server.server_address[1]}"

    def start(self) -> None:
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def close(self) -> None:
        self.server.shutdown()
        self.server.server_close()

    def add_customer(self, canister: str, domain: str) -> None:
        """What the canister makes at Amazon for a domain, without the canister"""
        arn = f"arn:aws:ses:{self.region}:{self.account}:"
        for operation, params in [
            ("CreateEmailIdentity", {"EmailIdentity": domain}),
            ("CreateTenant", {"TenantName": canister}),
            *(
                (
                    "CreateTenantResourceAssociation",
                    {"TenantName": canister, "ResourceArn": arn + resource},
                )
                for resource in (
                    f"identity/{domain}",
                    f"configuration-set/{self.ses.configuration_set}",
                )
            ),
        ]:
            self.ses.answer(model.Call("ses", operation, params))

    # Requests

    def reply(
        self, method: str, target: str, headers: Dict[str, str], body: bytes
    ) -> Reply:
        host, _, path = target[1:].partition("/")
        if host in ("", "mock"):
            return self._own(method, path, headers, body)
        with self.lock:
            self.requests = self.requests[-999:] + [f"{method} {target.split('?')[0]}"]
            if any(fnmatch(host, one) for one in self.settings.down):
                return None
        if host in RESOLVERS and path.startswith("dns-query?dns="):
            with self.lock:
                data = dns.answer(path.partition("=")[2], self._zone())
            return 200, {"content-type": "application/dns-message"}, data
        if host.endswith(".api.aws"):
            return self._amazon(method, host, "/" + path, headers, body)
        if (method, path) == ("GET", ".well-known/ic-smtp-canister-id"):
            return self._site(host)
        return 404, {}, b""

    def _site(self, domain: str) -> Reply:
        sites = self.settings.sites
        found = sites.get(domain, sites.get("*", 404))
        if isinstance(found, int):
            return found, {}, b""
        return 200, {"content-type": "text/plain"}, f"{found}\n".encode()

    # DNS

    def _zone(self) -> dns.Zone:
        zone: dns.Zone = {}
        if not self.settings.records:
            return zone
        feedback = f"10 feedback-smtp.{self.region}.amazonses.com"
        for name, identity in self.ses.identities.items():
            if name in self.settings.no_records:
                continue
            for token in identity["tokens"]:
                value = f"{token}.dkim.amazonses.com"
                zone[(f"{token}._domainkey.{name}", "CNAME")] = [value]
            zone[(f"bounces.{name}", "MX")] = [feedback]
            zone[(f"bounces.{name}", "TXT")] = ["v=spf1 include:amazonses.com ~all"]
            zone[(f"_dmarc.{name}", "TXT")] = ["v=DMARC1; p=none"]
        return zone

    def _found(self, domain: str) -> bool:
        return self.settings.records and domain not in self.settings.no_records

    # Amazon

    def _amazon(
        self, method: str, host: str, path: str, headers: Dict[str, str], body: bytes
    ) -> Reply:
        service = "ses" if host.startswith("email.") else host.partition(".")[0]
        fault = ""
        try:
            access.check_signature(method, host, path, headers, body, self.keys)
            call = model.read(service, method, path, headers, body)
            with self.lock:
                if call.operation == "SendEmail":
                    fault = self._next_fault()
                answer = self._answer(call, fault)
            model.check_answer(call, answer)
        except model.Refusal as refusal:
            if refusal.error in (
                "SerializationException",
                "UnknownOperationException",
                "UnsupportedMediaTypeException",
                "InvalidSignatureException",
            ) or (refusal.error == "BadRequestException" and ": " in refusal.message):
                self.problems.append(f"{method} {path}: {refusal}")
            if refusal.status == 0:
                return None
            return self._refusal(service, refusal)
        if fault in ("slow", "timeout"):
            time.sleep(8 if fault == "slow" else 40)
        if fault == "taken_lost":
            return None
        if fault == "taken_broken":
            return self._refusal(service, model.Refusal(500, "InternalFailure", ""))
        return 200, {"content-type": "application/json"}, json.dumps(answer).encode()

    @staticmethod
    def _refusal(service: str, refusal: model.Refusal) -> Reply:
        error = {"message": refusal.message}
        headers = {"content-type": "application/json"}
        if service == "sqs":
            error["__type"] = "com.amazonaws.sqs#" + refusal.error
        else:
            headers["x-amzn-errortype"] = refusal.error + ":"
        return refusal.status, headers, json.dumps(error).encode()

    def _next_fault(self) -> str:
        fault = self.settings.fault
        if fault and self.settings.times > 0:
            self.settings.times -= 1
            if self.settings.times == 0:
                self.settings.fault = ""
        return fault

    def _answer(self, call: model.Call, fault: str) -> Dict[str, Any]:
        refusals = {
            "refused": (400, "MessageRejected", "Bad file for a@b.example"),
            "throttled": (429, "TooManyRequestsException", "Maximum sending rate"),
            "broken": (500, "InternalFailure", ""),
            "lost": (0, "", ""),
            "no_right": (403, "AccessDeniedException", "Not authorized"),
        }
        self._take_settings()
        if call.service == "sqs":
            action = call.operation.replace("Batch", "")
            arn = f"arn:aws:sqs:{self.region}:" + self.queue.path[1:].replace("/", ":")
            access.check_rights(self.rights, "sqs:" + action, [arn])
            return self.queue.answer(call)
        access.check_rights(
            self.rights, "ses:" + call.operation, self.ses.resources(call)
        )
        if fault in refusals:
            raise model.Refusal(*refusals[fault])
        answer = self.ses.answer(call)
        if call.operation == "SendEmail":
            self._report(self.ses.mails[-1])
            if fault == "repeated":
                answer = self.ses.answer(call)
                self._report(self.ses.mails[-1])
        return answer

    def _take_settings(self) -> None:
        self.ses.sandbox = self.settings.sandbox
        self.ses.quota = self.settings.quota
        self.ses.account = self.settings.account
        for tenant in self.ses.tenants.values():
            paused = tenant.name in self.settings.paused_tenants
            tenant.status = "DISABLED" if paused else "ENABLED"

    def _report(self, mail: Mail) -> None:
        found = events.outcomes(mail, self.settings.outcome)
        self.outcomes[mail.id] = [kind for kind, _ in found]
        # Without a configuration set Amazon reports nothing
        if self.settings.reports == "never" or not mail.configuration_set:
            return
        for kind, rest in found:
            content = events.event(mail, kind, rest, self.account)
            message = events.wrapped(content, self.envelope, self.region, self.account)
            delay = 3600 if self.settings.reports == "late" else 0
            for _ in range(2 if self.settings.reports == "twice" else 1):
                self.queue.put(message, delay)

    # The mock's own page and calls

    def state(self) -> Dict[str, Any]:
        with self.lock:
            return {
                "settings": asdict(self.settings),
                "faults": FAULTS,
                "mails": [
                    {**mail.shown(), "outcomes": self.outcomes.get(mail.id, [])}
                    for mail in reversed(self.ses.mails)
                ],
                "identities": {
                    name: self.ses.verified(name) for name in self.ses.identities
                },
                "tenants": {
                    name: tenant.status for name, tenant in self.ses.tenants.items()
                },
                "reports_waiting": len(self.queue.messages),
                "problems": self.problems[-50:],
                "requests": self.requests[-50:],
            }

    def change(self, **changes: Any) -> None:
        """Changes settings; raises ValueError for one that is none"""
        with self.lock:
            self.settings.change(changes)

    def _own(
        self, method: str, path: str, headers: Dict[str, str], body: bytes
    ) -> Reply:
        # Only its own page and programs: not a website in the same browser
        host = headers.get("host", "").partition(":")[0]
        if host not in ("localhost", "127.0.0.1"):
            return 403, {}, b""
        json_type = {"content-type": "application/json"}
        if (method, path) == ("GET", ""):
            return 200, {"content-type": "text/html; charset=utf-8"}, PAGE.read_bytes()
        if (method, path) == ("GET", "state"):
            return 200, json_type, json.dumps(self.state()).encode()
        if method == "POST" and headers.get("content-type") == "application/json":
            if path == "clear":
                with self.lock:
                    self.ses.mails.clear()
                    self.queue.messages.clear()
                    self.problems.clear()
                return 200, json_type, b"{}"
            if path == "settings":
                try:
                    self.change(**json.loads(body))
                except (TypeError, ValueError) as error:
                    return 400, json_type, json.dumps({"error": str(error)}).encode()
                return 200, json_type, b"{}"
        return 404, {}, b""
