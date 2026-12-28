"""A server that stands in for Amazon: it answers, refuses, fails, stays silent
or answers late, and counts what reaches it. It checks each request's signature
with an implementation of its own."""

# pylint: disable=missing-function-docstring, invalid-name

import calendar
import hashlib
import hmac
import json
import re
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Any, Dict, List, Optional, Tuple

KEY_ID = "AKIDEXAMPLEAKIDEXAMPLE"
SECRET = "wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY"

Answer = Tuple[int, Dict[str, Any], str]  # status, body, the error's name


def _hmac(key: bytes, text: str) -> bytes:
    return hmac.new(key, text.encode(), hashlib.sha256).digest()


def signature_problem(
    method: str, path: str, headers: Dict[str, str], body: bytes
) -> Optional[str]:
    """Why Amazon would refuse the request, or None"""
    found = re.fullmatch(
        r"AWS4-HMAC-SHA256 Credential=(\w+)/(\d{8})/([\w-]+)/(\w+)/aws4_request, "
        r"SignedHeaders=([\w;-]+), Signature=([0-9a-f]{64})",
        headers.get("authorization", ""),
    )
    if not found:
        return "no signature"
    key_id, date, region, service, names, signature = found.groups()
    if key_id != KEY_ID:
        return "unknown key"
    at = headers["x-amz-date"]
    sent = calendar.timegm(time.strptime(at, "%Y%m%dT%H%M%SZ"))
    if at[:8] != date or abs(time.time() - sent) > 300:
        return "wrong time"
    if not {"host", "x-amz-date"} <= set(names.split(";")):
        return "headers not signed"
    canonical = "\n".join(
        [
            method,
            path,
            "",
            *(f"{name}:{headers[name].strip()}" for name in names.split(";")),
            "",
            names,
            hashlib.sha256(body).hexdigest(),
        ]
    )
    scope = f"{date}/{region}/{service}/aws4_request"
    to_sign = "\n".join(
        [
            "AWS4-HMAC-SHA256",
            at,
            scope,
            hashlib.sha256(canonical.encode()).hexdigest(),
        ]
    )
    key = f"AWS4{SECRET}".encode()
    for part in (date, region, service, "aws4_request"):
        key = _hmac(key, part)
    if hmac.new(key, to_sign.encode(), hashlib.sha256).hexdigest() != signature:
        return "wrong signature"
    return None


class FakeAmazon:
    """Its mode says what happens to a mail; the account always answers"""

    def __init__(self) -> None:
        self.mode = "sent"
        self.mails: List[Dict[str, Any]] = []  # every one that reached it
        self.requests: List[str] = []
        self.problems: List[str] = []
        self.account = {
            "SendingEnabled": True,
            "ProductionAccessEnabled": False,
            "EnforcementStatus": "HEALTHY",
            "SendQuota": {
                "Max24HourSend": 50000,
                "MaxSendRate": 14,
                "SentLast24Hours": 0,
            },
        }
        fake = self

        class Handler(BaseHTTPRequestHandler):
            """One request"""

            def handle_any(self) -> None:
                size = int(self.headers.get("content-length") or 0)
                body = self.rfile.read(size)
                headers = {name.lower(): value for name, value in self.headers.items()}
                fake.requests.append(f"{self.command} {self.path}")
                problem = signature_problem(self.command, self.path, headers, body)
                if problem:
                    fake.problems.append(problem)
                    answer: Optional[Answer] = (403, {}, "SignatureDoesNotMatch")
                else:
                    answer = fake.answer(self.command, self.path, body)
                if answer is None:
                    return  # HTTP/1.0: the connection closes
                status, reply, error = answer
                data = json.dumps(reply).encode()
                self.send_response(status)
                self.send_header("content-type", "application/json")
                self.send_header("content-length", str(len(data)))
                if error:
                    self.send_header("x-amzn-errortype", error)
                self.end_headers()
                self.wfile.write(data)

            do_GET = do_POST = do_PUT = do_DELETE = handle_any

            def log_message(self, *_: Any) -> None:  # pylint: disable=arguments-differ
                pass

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://localhost:{self.server.server_address[1]}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def close(self) -> None:
        self.server.shutdown()

    def answer(self, method: str, path: str, body: bytes) -> Optional[Answer]:
        if (method, path) == ("GET", "/v2/email/account"):
            return 200, self.account, ""
        if (method, path) != ("POST", "/v2/email/outbound-emails"):
            return 404, {}, "UnknownOperationException"
        self.mails.append(json.loads(body))
        number = f"0100-{len(self.mails)}"
        if self.mode == "refused":
            return 400, {"message": "Bad file for a@b.example"}, "MessageRejected"
        if self.mode == "busy":
            return 429, {"message": "Rate exceeded"}, "TooManyRequestsException"
        if self.mode == "broken":
            return 500, {}, "InternalFailure"
        if self.mode == "silent":
            return None
        if self.mode == "slow":
            time.sleep(8)
        return 200, {"MessageId": number}, ""
