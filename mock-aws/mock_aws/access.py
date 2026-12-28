"""Who may call: the request's signature, by botocore, and the rights that the
policy gives to the canister's user"""

import calendar
import fnmatch
import json
import re
import time
from pathlib import Path
from typing import Any, Dict, List, Mapping

from botocore.auth import SigV4Auth
from botocore.awsrequest import AWSRequest
from botocore.credentials import Credentials

from .model import Refusal

# The key that Amazon's documentation uses in its examples
KEY_ID = "AKIAIOSFODNN7EXAMPLE"
SECRET = "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY"
POLICY = Path(__file__).parent.parent / "policy.json"

_HEADER = re.compile(
    r"AWS4-HMAC-SHA256 Credential=([^/,]+)/(\d{8})/([\w-]+)/(\w+)/aws4_request, "
    r"SignedHeaders=([\w;-]+), Signature=([0-9a-f]{64})"
)


def check_signature(
    method: str,
    host: str,
    path: str,
    headers: Mapping[str, str],
    body: bytes,
    keys: Mapping[str, str],
) -> None:
    """Raises Refusal unless the request is signed for this host, now"""
    found = _HEADER.fullmatch(headers.get("authorization", ""))
    if not found:
        raise Refusal(403, "MissingAuthenticationTokenException", "")
    key_id, date, region, service, names, signature = found.groups()
    if key_id not in keys:
        raise Refusal(
            403,
            "UnrecognizedClientException",
            "The security token included in the request is invalid.",
        )
    subdomain = {"ses": "email"}.get(service, service)
    if host != f"{subdomain}.{region}.api.aws":
        raise Refusal(403, "InvalidSignatureException", "Credential of another scope")
    at = headers.get("x-amz-date", "")
    signed = names.split(";")
    check_date(at, date)
    must = {"host"} | {name for name in headers if name.startswith("x-amz-")}
    if not must <= set(signed):
        raise Refusal(403, "InvalidSignatureException", "Not all headers are signed")
    if signature != _signature(method, host, path, headers, body, found, keys[key_id]):
        raise Refusal(
            403,
            "InvalidSignatureException",
            "The request signature we calculated does not match the signature "
            "you provided.",
        )


def check_date(at: str, date: str) -> None:
    """Raises Refusal unless the time is one of now, on this date"""
    try:
        made = calendar.timegm(time.strptime(at, "%Y%m%dT%H%M%SZ"))
    except ValueError:
        made = None
    if made is None or len(at) != 16 or at[:8] != date:
        raise Refusal(403, "IncompleteSignatureException", "x-amz-date")
    if abs(time.time() - made) > 300:
        raise Refusal(403, "InvalidSignatureException", "Signature expired")


def _signature(  # pylint: disable=too-many-arguments, too-many-positional-arguments
    method: str,
    host: str,
    path: str,
    headers: Mapping[str, str],
    body: bytes,
    found: "re.Match[str]",
    secret: str,
) -> str:
    key_id, _, region, service, names, _ = found.groups()
    signed = {name: headers.get(name, "") for name in names.split(";")}
    signed["host"] = host
    request = AWSRequest(
        method=method, url=f"https://{host}{path}", data=body, headers=signed
    )
    request.context["timestamp"] = headers["x-amz-date"]
    auth = SigV4Auth(Credentials(key_id, secret), service, region)
    to_sign = auth.string_to_sign(request, auth.canonical_request(request))
    return str(auth.signature(to_sign, request))


def policy(account: str, region: str, configuration_set: str, queue: str) -> Any:
    """policy.json, for this account"""
    text = POLICY.read_text(encoding="utf-8")
    for name, value in [
        ("ACCOUNT", account),
        ("REGION", region),
        ("CONFIGURATION_SET", configuration_set),
        ("QUEUE", queue),
    ]:
        text = text.replace(f"<{name}>", value)
    return json.loads(text)


def _list(value: Any) -> List[str]:
    return value if isinstance(value, list) else [value]


def check_rights(rights: Dict[str, Any], action: str, resources: List[str]) -> None:
    """Raises Refusal unless the policy allows the action on each resource. It
    knows only Allow, with no conditions."""
    for resource in resources:
        if not any(
            any(fnmatch.fnmatchcase(action, one) for one in _list(rule["Action"]))
            and any(
                fnmatch.fnmatchcase(resource, one) for one in _list(rule["Resource"])
            )
            for rule in rights["Statement"]
            if rule["Effect"] == "Allow" and "Condition" not in rule
        ):
            raise Refusal(
                403,
                "AccessDeniedException",
                f"The user is not authorized to perform: {action} on resource: "
                f"{resource}",
            )
