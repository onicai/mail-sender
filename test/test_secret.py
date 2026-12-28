"""The secret of a key to Amazon is read in one place only, and only to sign"""

# pylint: disable=missing-function-docstring

import re
from pathlib import Path

ROOT = Path(__file__).parent.parent
SOURCES = sorted(
    path for path in (ROOT / "src").glob("*.*") if not path.name.startswith("._")
)


def code(path: Path) -> str:
    """Without its comments"""
    return re.sub(r"//.*", "", path.read_text())


def test__only_keys_cpp_touches_the_keys_table() -> None:
    touching = {
        path.name
        for path in SOURCES
        if re.search(r"\b(FROM|INTO|UPDATE|JOIN|TABLE)\s+keys\b", code(path), re.I)
    }
    assert touching == {"keys.cpp", "database.cpp"}  # which creates it


def test__the_secret_is_selected_once_to_sign() -> None:
    text = code(ROOT / "src" / "keys.cpp")
    assert len(re.findall(r"SELECT[^;]*\bsecret\b", text, re.I)) == 1
    signing = text[text.index("std::optional<std::string> sign(") :]
    assert "SELECT id, secret" in signing


def test__no_reply_has_a_secret() -> None:
    did = (ROOT / "src" / "mail-sender.did").read_text()
    lines = [line for line in did.splitlines() if "secret_access_key" in line]
    assert len(lines) == 1
    assert lines[0].strip().startswith('"set_key" : (record {')
    assert "secret" not in lines[0].split("->")[1]


def test__nothing_prints_to_the_canister_log() -> None:
    for path in SOURCES:
        assert "debug_print" not in code(path), path.name
        assert not re.search(r"\b(printf|cout|cerr)\b", code(path)), path.name
