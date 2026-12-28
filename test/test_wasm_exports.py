"""The production build exports its entry points and no others: a dev_ method in
it would let a controller send the mail elsewhere.

$ make build-all
$ make test-wasm-exports
"""

# pylint: disable=missing-function-docstring

import re
from pathlib import Path
from typing import Set, Tuple

import pytest

ROOT = Path(__file__).parent.parent
SYSTEM = {
    "canister_init",
    "canister_inspect_message",
    "canister_post_upgrade",
    # refuses an upgrade while a call is open
    "canister_pre_upgrade",
    "canister_global_timer",
}
RUNTIME = {"__icpp_yield", "__icpp_timer"}  # the toolchain's own methods


def leb128(data: bytes, at: int) -> Tuple[int, int]:
    value = shift = 0
    while True:
        byte = data[at]
        at += 1
        value |= (byte & 0x7F) << shift
        shift += 7
        if byte < 0x80:
            return value, at


def functions(wasm: Path) -> Set[str]:
    data = wasm.read_bytes()
    assert data[:4] == b"\0asm"
    at, found = 8, set()
    while at < len(data):
        section = data[at]
        size, at = leb128(data, at + 1)
        end = at + size
        if section == 7:
            count, at = leb128(data, at)
            for _ in range(count):
                length, at = leb128(data, at)
                name, kind = data[at : at + length].decode(), data[at + length]
                _, at = leb128(data, at + length + 1)
                if kind == 0:
                    found.add(name)
        at = end
    return found


def methods(did: Path) -> Set[str]:
    text = re.sub(r"\s*//.*", "", did.read_text())
    service = text.split("service :", 1)[1]
    kinds = re.findall(r'^\s*"(\w+)"\s*:.*?(query)?;$', service, re.M)
    return {f"canister_{kind or 'update'} {name}" for name, kind in kinds}


@pytest.mark.parametrize(
    "wasm, did",
    [
        ("mail-sender.wasm", "src/mail-sender.did"),
        ("mail-sender-test.wasm", "test/mail-sender-test.did"),
    ],
)
def test__a_module_exports_exactly_its_entry_points(wasm: str, did: str) -> None:
    found = functions(ROOT / "build" / wasm)
    own = {name for name in found if name.split(" ")[-1] not in RUNTIME}
    assert own == SYSTEM | methods(ROOT / did)


def test__only_the_test_build_can_be_led_to_a_mock() -> None:
    # The rewriting of the addresses is compiled in with dev_server alone
    source = (ROOT / "src" / "outcall.cpp").read_text()
    outside = re.sub(r"#ifdef MAIL_SENDER_TEST_HOOKS.*?#endif", "", source, flags=re.S)
    assert "test_server" in source and "test_server" not in outside
    normal = (ROOT / "build" / "mail-sender.wasm").read_bytes()
    test = (ROOT / "build" / "mail-sender-test.wasm").read_bytes()
    assert b"dev_server" in test and b"dev_server" not in normal
    assert b"api.aws" in normal and b"http://" not in normal
