"""Amazon's own description of its calls, as botocore carries it: which call a
request is, and whether its fields are right"""

# pylint can't see through botocore's cached properties
# pylint: disable=not-an-iterable, unsupported-membership-test, using-constant-test

import base64
import binascii
import json
import re
from typing import Any, Dict, List, Mapping, NamedTuple, Optional, Tuple
from urllib.parse import unquote

import botocore.session
from botocore.model import OperationModel, ServiceModel

_SESSION = botocore.session.get_session()
SERVICES: Dict[str, ServiceModel] = {
    "ses": _SESSION.get_service_model("sesv2"),
    "sqs": _SESSION.get_service_model("sqs"),
}


class Refusal(Exception):
    """An answer that is an error"""

    def __init__(self, status: int, error: str, message: str) -> None:
        super().__init__(f"{status} {error}: {message}")
        self.status = status
        self.error = error
        self.message = message


class Call(NamedTuple):
    """One request to Amazon"""

    service: str
    operation: str
    params: Dict[str, Any]


def problems(  # pylint: disable=too-many-return-statements
    shape: Any, value: Any, where: str = ""
) -> List[str]:
    """What is wrong with a value. A field that Amazon does not know counts:
    Amazon would ignore it, and we would never hear of a typing error."""
    kind = shape.type_name
    if kind == "structure":
        if not isinstance(value, dict):
            return [f"{where}: no object"]
        out = [
            f"{where}.{name}: missing"
            for name in shape.required_members
            if name not in value
        ]
        for name, one in value.items():
            if name in shape.members:
                out += problems(shape.members[name], one, f"{where}.{name}")
            else:
                out.append(f"{where}.{name}: unknown")
        return out
    if kind == "list":
        if not isinstance(value, list):
            return [f"{where}: no list"]
        out = _size(shape, len(value), where)
        for number, one in enumerate(value):
            out += problems(shape.member, one, f"{where}[{number}]")
        return out
    if kind == "map":
        if not isinstance(value, dict):
            return [f"{where}: no map"]
        return [
            problem
            for name, one in value.items()
            for problem in problems(shape.value, one, f"{where}.{name}")
        ]
    if kind == "blob":
        try:
            size = len(base64.b64decode(value, validate=True))
        except (TypeError, ValueError, binascii.Error):
            return [f"{where}: no base64"]
        return _size(shape, size, where)
    if kind == "boolean":
        return [] if isinstance(value, bool) else [f"{where}: no boolean"]
    if kind in ("integer", "long", "double", "float", "timestamp"):
        kinds = int if kind in ("integer", "long") else (int, float)
        good = isinstance(value, kinds) and not isinstance(value, bool)
        return _size(shape, value, where) if good else [f"{where}: no number"]
    if not isinstance(value, str):
        return [f"{where}: no text"]
    out = _size(shape, len(value), where)
    allowed = getattr(shape, "enum", None)
    if allowed and value not in allowed:
        out.append(f"{where}: none of {', '.join(allowed)}")
    pattern = shape.metadata.get("pattern")
    if pattern and not re.search(pattern, value):
        out.append(f"{where}: not like {pattern}")
    return out


def _size(shape: Any, size: float, where: str) -> List[str]:
    least = shape.metadata.get("min")
    most = shape.metadata.get("max")
    if least is not None and size < least:
        return [f"{where}: less than {least}"]
    if most is not None and size > most:
        return [f"{where}: more than {most}"]
    return []


def _body(body: bytes) -> Dict[str, Any]:
    if not body:
        return {}
    try:
        value = json.loads(body)
    except ValueError as error:
        raise Refusal(400, "SerializationException", str(error)) from error
    if not isinstance(value, dict):
        raise Refusal(400, "SerializationException", "no object")
    return value


def _find(method: str, path: str) -> Optional[Tuple[OperationModel, Dict[str, str]]]:
    model = SERVICES["ses"]
    for name in model.operation_names:
        operation = model.operation_model(name)
        if operation.http["method"] != method:
            continue
        template = operation.http["requestUri"]
        pattern = re.sub(r"\\\{(\w+)\\\}", r"(?P<\1>[^/]+)", re.escape(template))
        if found := re.fullmatch(pattern, path):
            return operation, {k: unquote(v) for k, v in found.groupdict().items()}
    return None


def read(
    service: str, method: str, path: str, headers: Mapping[str, str], body: bytes
) -> Call:
    """The call that a request makes, or raises Refusal"""
    kind = headers.get("content-type", "")
    params: Dict[str, Any]
    if service == "sqs":
        prefix, _, name = headers.get("x-amz-target", "").partition(".")
        model = SERVICES["sqs"]
        if (method, path) != ("POST", "/") or prefix != model.metadata["targetPrefix"]:
            raise Refusal(400, "UnknownOperationException", "")
        if kind != "application/x-amz-json-1.0" or name not in model.operation_names:
            raise Refusal(400, "UnknownOperationException", "")
        operation = model.operation_model(name)
        params = _body(body)
        # SQS checks a few limits itself, which its description has not
    else:
        found = _find(method, path)
        if not found:
            raise Refusal(404, "UnknownOperationException", "")
        operation, in_path = found
        if body and kind != "application/json":
            raise Refusal(415, "UnsupportedMediaTypeException", kind)
        params = {**_body(body), **in_path}
    shape = operation.input_shape
    wrong = problems(shape, params) if shape else []
    if wrong:
        raise Refusal(400, "BadRequestException", "; ".join(wrong[:10]))
    return Call(service, operation.name, params)


def check_answer(call: Call, answer: Dict[str, Any]) -> None:
    """The mock may not invent an answer that Amazon would never give"""
    shape = SERVICES[call.service].operation_model(call.operation).output_shape
    wrong = problems(shape, answer) if shape else []
    assert not wrong, f"{call.operation}: {wrong}"
