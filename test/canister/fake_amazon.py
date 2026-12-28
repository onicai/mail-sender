"""A server that stands in for Amazon, the DNS and all websites. As Amazon it
answers, refuses, fails, stays silent or answers late, and counts what reaches
it. It checks each request's signature with an implementation of its own."""

# pylint: disable=missing-function-docstring, invalid-name
# pylint: disable=too-many-return-statements

import base64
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
TOKENS = ["tokenone", "tokentwo", "tokenthree"]


def dns_answer(query: str) -> bytes:
    """The DKIM records of every domain, and no others (RFC 1035, 8484)"""
    message = base64.urlsafe_b64decode(query + "=" * (-len(query) % 4))
    end = message.index(b"\0", 12) + 5
    question, token = message[12:end], message[13 : 13 + message[12]].decode()
    if token not in TOKENS or question[-4:] != b"\0\5\0\1":
        return b"\0\0\x81\x83\0\1\0\0\0\0\0\0" + question
    labels = (f"{token}.dkim.amazonses.com").split(".")
    value = b"".join(bytes([len(x)]) + x.encode() for x in labels) + b"\0"
    # The answer's name points back to the question's
    record = b"\xc0\x0c\0\5\0\1\0\0\0\x3c" + len(value).to_bytes(2, "big") + value
    return b"\0\0\x81\x80\0\1\0\1\0\0\0\0" + question + record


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
        self.mail_server = ""  # what each domain's file names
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
                if not self.path.startswith("/v2/"):
                    self.send_response(200)
                    self.end_headers()
                    query = self.path.split("?dns=")
                    self.wfile.write(
                        dns_answer(query[1])
                        if len(query) == 2
                        else f"{fake.mail_server}\n".encode()
                    )
                    return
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
        if path.startswith("/v2/email/identities/") and method == "GET":
            dkim = {"Status": "SUCCESS", "Tokens": TOKENS}
            # The nodes agree in spite of this
            other = {"Tags": [{"Key": "now", "Value": str(time.time())}]}
            verified = {"VerifiedForSendingStatus": True, "DkimAttributes": dkim}
            return 200, {**verified, **other}, ""
        if path.startswith(("/v2/email/identities", "/v2/email/tenants")):
            return 200, {}, ""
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
