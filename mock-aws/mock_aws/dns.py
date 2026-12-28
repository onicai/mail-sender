"""DNS over HTTPS (RFC 1035 and 8484), for the names that the mock knows"""

import base64
import struct
from typing import Dict, List, Tuple

TYPES = {"CNAME": 5, "MX": 15, "TXT": 16}
Zone = Dict[Tuple[str, str], List[str]]  # (name, type) to its values


def _name(name: str) -> bytes:
    labels = [label.encode() for label in name.split(".") if label]
    return b"".join(bytes([len(label)]) + label for label in labels) + b"\0"


def _value(kind: str, value: str) -> bytes:
    if kind == "MX":
        priority, _, host = value.partition(" ")
        return struct.pack("!H", int(priority)) + _name(host)
    if kind == "TXT":
        data = value.encode()
        parts = [data[at : at + 255] for at in range(0, len(data), 255)] or [b""]
        return b"".join(bytes([len(part)]) + part for part in parts)
    return _name(value)


def question(query: str) -> Tuple[int, str, str, bytes]:
    """The number of the query in ?dns=, the name and the type that it asks for, and
    the question itself"""
    message = base64.urlsafe_b64decode(query + "=" * (-len(query) % 4))
    labels, at = [], 12
    while message[at]:
        labels.append(message[at + 1 : at + 1 + message[at]].decode("ascii"))
        at += 1 + message[at]
    code = int.from_bytes(message[at + 1 : at + 3], "big")
    kind = next((name for name, one in TYPES.items() if one == code), "")
    number = int.from_bytes(message[:2], "big")
    return number, ".".join(labels).lower(), kind, message[12 : at + 5]


def answer(query: str, zone: Zone) -> bytes:
    """What a resolver replies: the records, or that there is no such name"""
    number, name, kind, asked = question(query)
    values = zone.get((name, kind), [])
    exists = any(one == name for one, _ in zone)
    flags = 0x8180 if exists else 0x8183
    out = struct.pack("!6H", number, flags, 1, len(values), 0, 0) + asked
    for value in values:
        data = _value(kind, value)
        # 0xC00C points back to the question's name
        out += struct.pack("!3HIH", 0xC00C, TYPES[kind], 1, 60, len(data)) + data
    return out
